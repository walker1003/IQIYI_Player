#include "VideoDecoder.h"
#include <QDebug>
#include <chrono>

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
    m_durationSec = 0.0; // 重置时长
    start();
}

void VideoDecoder::stop() {
    m_stopFlag = true;
}

void VideoDecoder::seek(double targetSec) {
    if (targetSec < 0.0) targetSec = 0.0;
    m_seekTargetSec = targetSec;
    m_seekReq = true; // 发起异步跳转请求
}

// 【新增：帧复制推流接口实现】
void VideoDecoder::pushVideoFrame(const VideoFrame& frame) {
    if (frame.rgbData.empty() || frame.width <= 0 || frame.height <= 0) return;

    // 进行帧复制（深拷贝），发射给 OpenGL
    VideoFrame copiedFrame = frame;
    emit frameReady(copiedFrame);
}

void VideoDecoder::pushRgbData(const uint8_t* data, int size, int width, int height, double pts) {
    if (!data || size <= 0 || width <= 0 || height <= 0) return;

    VideoFrame vFrame;
    vFrame.width = width;
    vFrame.height = height;
    vFrame.pts = pts;
    vFrame.rgbData.assign(data, data + size); // 深拷贝像素缓存

    emit frameReady(vFrame);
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

    // 计算并抛出总时长
    double totalSec = 0.0;
    if (fmtCtx->duration != AV_NOPTS_VALUE) {
        totalSec = fmtCtx->duration / static_cast<double>(AV_TIME_BASE);
    }
    else if (videoStream->duration != AV_NOPTS_VALUE) {
        totalSec = videoStream->duration * av_q2d(videoStream->time_base);
    }

    m_durationSec = totalSec;
    emit sigDurationChanged(totalSec);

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
    bool isSeeking = false;
    double seekTargetTime = 0.0;

    // 3. 视频流式解码循环
    while (!m_stopFlag) {
        // ==================== A. 处理 Seek 跳转 ====================
        if (m_seekReq) {
            seekTargetTime = m_seekTargetSec.load();
            int64_t targetTimestamp = (int64_t)(seekTargetTime / av_q2d(videoStream->time_base));

            if (av_seek_frame(fmtCtx, videoStreamIdx, targetTimestamp, AVSEEK_FLAG_BACKWARD) >= 0) {
                avcodec_flush_buffers(codecCtx);
                isEof = false;
                isSeeking = true;
            }
            m_seekReq = false;
        }

        // ==================== B. 处理末尾保护 ====================
        if (isEof) {
            QThread::msleep(10);
            continue;
        }

        auto startTime = std::chrono::steady_clock::now();

        // ==================== C. 正常读取与解码 ====================
        int ret = av_read_frame(fmtCtx, packet);
        if (ret < 0) {
            if (ret == AVERROR_EOF) isEof = true;
            continue;
        }

        if (packet->stream_index == videoStreamIdx) {
            if (avcodec_send_packet(codecCtx, packet) == 0) {
                while (avcodec_receive_frame(codecCtx, frame) == 0) {
                    if (m_stopFlag || m_seekReq) break;

                    double pts = 0.0;
                    if (frame->pts != AV_NOPTS_VALUE) {
                        pts = frame->pts * av_q2d(videoStream->time_base);
                    }

                    // 精准 Seek 过滤
                    if (isSeeking) {
                        if (pts < seekTargetTime) {
                            continue;
                        }
                        else {
                            isSeeking = false;
                        }
                    }

                    // 色彩空间转换
                    sws_scale(
                        swsCtx, (const uint8_t* const*)frame->data, frame->linesize,
                        0, height, frameRGB->data, frameRGB->linesize
                    );

                    // 【使用统一推流接口】深拷贝并发射给 OpenGL 渲染
                    pushRgbData(rgbBuffer.data(), numBytes, width, height, pts);

                    // 扣除解码耗时的平滑节奏控制
                    auto endTime = std::chrono::steady_clock::now();
                    int64_t decodeCostMs = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();

                    int64_t sleepMs = defaultFrameDurationMs - decodeCostMs;
                    if (sleepMs > 0) {
                        int64_t elapsed = 0;
                        while (elapsed < sleepMs && !m_stopFlag && !m_seekReq) {
                            QThread::msleep(2);
                            elapsed += 2;
                        }
                    }

                    startTime = std::chrono::steady_clock::now();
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