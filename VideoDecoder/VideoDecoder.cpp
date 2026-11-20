#include "VideoDecoder.h"
#include <QDebug>

// 仅在 .cpp 内部引入 FFmpeg
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>
#include <libavutil/time.h>
}

#pragma comment(lib, "avformat.lib")
#pragma comment(lib, "avcodec.lib")
#pragma comment(lib, "avutil.lib")
#pragma comment(lib, "swscale.lib")

struct VideoDecoder::VideoDecoderPrivate {
    // 可存放私有扩展状态
};

VideoDecoder::VideoDecoder(QObject* parent)
    : QThread(parent)
    , d(new VideoDecoderPrivate())
{
    qRegisterMetaType<VideoFrame>("VideoFrame");
}

VideoDecoder::~VideoDecoder() {
    stop();
    wait();
    delete d;
    d = nullptr;
}

void VideoDecoder::playFile(const QString& filePath) {
    stop();
    wait();

    m_filePath = filePath;
    m_stopFlag = false;
    m_seekReq = false;
    start();
}

void VideoDecoder::stop() {
    m_stopFlag = true;
}

// 【新增】外部调用的跳转接口
void VideoDecoder::seek(double targetSec) {
    if (targetSec < 0.0) targetSec = 0.0;
    m_seekTargetSec = targetSec;
    m_seekReq = true; // 发起异步跳转请求
}

void VideoDecoder::run() {
    AVFormatContext* fmtCtx = nullptr;
    AVCodecContext* codecCtx = nullptr;
    SwsContext* swsCtx = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    AVFrame* frameRGB = nullptr;

    std::string pathStr = m_filePath.toStdString();
    if (avformat_open_input(&fmtCtx, pathStr.c_str(), nullptr, nullptr) != 0) {
        qDebug() << "VideoDecoder: 无法打开文件:" << m_filePath;
        return;
    }

    if (avformat_find_stream_info(fmtCtx, nullptr) < 0) {
        avformat_close_input(&fmtCtx);
        return;
    }

    // 1. 查找视频流
    int videoStreamIdx = -1;
    for (unsigned int i = 0; i < fmtCtx->nb_streams; ++i) {
        if (fmtCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            videoStreamIdx = i;
            break;
        }
    }

    if (videoStreamIdx == -1) {
        qDebug() << "VideoDecoder: 未找到视频流";
        avformat_close_input(&fmtCtx);
        return;
    }

    AVStream* videoStream = fmtCtx->streams[videoStreamIdx];
    AVCodecParameters* codecPar = videoStream->codecpar;
    const AVCodec* codec = avcodec_find_decoder(codecPar->codec_id);
    if (!codec) {
        avformat_close_input(&fmtCtx);
        return;
    }

    codecCtx = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(codecCtx, codecPar);
    if (avcodec_open2(codecCtx, codec, nullptr) < 0) {
        avcodec_free_context(&codecCtx);
        avformat_close_input(&fmtCtx);
        return;
    }

    // 获取帧率与单帧时长
    AVRational frameRate = av_guess_frame_rate(fmtCtx, videoStream, nullptr);
    double fps = (frameRate.num && frameRate.den) ? av_q2d(frameRate) : 25.0;
    int64_t defaultFrameDurationMs = (int64_t)(1000.0 / fps);

    // 2. 初始化 SWS 图像色彩空间转换
    int width = codecCtx->width;
    int height = codecCtx->height;

    swsCtx = sws_getContext(
        width, height, codecCtx->pix_fmt,
        width, height, AV_PIX_FMT_RGB24,
        SWS_BILINEAR, nullptr, nullptr, nullptr
    );

    packet = av_packet_alloc();
    frame = av_frame_alloc();
    frameRGB = av_frame_alloc();

    int numBytes = av_image_get_buffer_size(AV_PIX_FMT_RGB24, width, height, 1);
    std::vector<uint8_t> rgbBuffer(numBytes);

    av_image_fill_arrays(
        frameRGB->data, frameRGB->linesize, rgbBuffer.data(),
        AV_PIX_FMT_RGB24, width, height, 1
    );

    bool isEof = false;

    // 3. 视频流式解码循环
    while (!m_stopFlag) {
        // ==================== A. 处理 Seek 跳转 ====================
        if (m_seekReq) {
            // 将目标秒数换算为视频流的时间戳
            int64_t targetTimestamp = (int64_t)(m_seekTargetSec / av_q2d(videoStream->time_base));

            // AVSEEK_FLAG_BACKWARD: 寻找前面最近的 I 关键帧，彻底杜绝花屏
            if (av_seek_frame(fmtCtx, videoStreamIdx, targetTimestamp, AVSEEK_FLAG_BACKWARD) >= 0) {
                // 【核心】冲刷解码器缓存，清空旧位置的参考帧
                avcodec_flush_buffers(codecCtx);
                isEof = false;
            }
            m_seekReq = false;
        }

        // ==================== B. 处理播放末尾保护 ====================
        if (isEof) {
            // 播放完毕后等待用户的下一次 Seek 操作，避免线程直接退出
            QThread::msleep(10);
            continue;
        }

        // ==================== C. 正常读取与解码 ====================
        int ret = av_read_frame(fmtCtx, packet);
        if (ret < 0) {
            if (ret == AVERROR_EOF) {
                isEof = true;
            }
            continue;
        }

        if (packet->stream_index == videoStreamIdx) {
            if (avcodec_send_packet(codecCtx, packet) == 0) {
                while (avcodec_receive_frame(codecCtx, frame) == 0) {
                    if (m_stopFlag || m_seekReq) break;

                    // 计算当前帧的实际时间戳 (秒)
                    double pts = 0.0;
                    if (frame->pts != AV_NOPTS_VALUE) {
                        pts = frame->pts * av_q2d(videoStream->time_base);
                    }

                    // 色彩空间转换 (YUV -> RGB24)
                    sws_scale(
                        swsCtx, (const uint8_t* const*)frame->data, frame->linesize,
                        0, height, frameRGB->data, frameRGB->linesize
                    );

                    // 打包成 VideoFrame 并发射给 UI 渲染
                    VideoFrame vFrame;
                    vFrame.width = width;
                    vFrame.height = height;
                    vFrame.pts = pts;
                    vFrame.rgbData.assign(rgbBuffer.begin(), rgbBuffer.end());

                    emit frameReady(vFrame);

                    // 帧间隔休眠控制
                    // 在休眠期间若检测到 Seek 请求，立刻提前跳出休眠响应
                    int64_t elapsed = 0;
                    while (elapsed < defaultFrameDurationMs && !m_stopFlag && !m_seekReq) {
                        QThread::msleep(5);
                        elapsed += 5;
                    }
                }
            }
        }
        av_packet_unref(packet);
    }

    // 4. 清理内存
    av_frame_free(&frameRGB);
    av_frame_free(&frame);
    av_packet_free(&packet);
    sws_freeContext(swsCtx);
    avcodec_free_context(&codecCtx);
    avformat_close_input(&fmtCtx);
}