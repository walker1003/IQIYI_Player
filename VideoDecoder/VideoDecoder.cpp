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
    // 可以在这里存放一些扩展状态
};

VideoDecoder::VideoDecoder(QObject* parent)
    : QThread(parent)
    , d(new VideoDecoderPrivate())
{
    // 注册元类型，确保 VideoFrame 可以在跨线程的信号槽中安全传递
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
    start();
}

void VideoDecoder::stop() {
    m_stopFlag = true;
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

    // 获取帧率（用于没有同步前的基础休眠，防止视频按几千帧速度极速放完）
    AVRational frameRate = av_guess_frame_rate(fmtCtx, videoStream, nullptr);
    double fps = (frameRate.num && frameRate.den) ? av_q2d(frameRate) : 25.0;
    int64_t defaultFrameDurationMs = (int64_t)(1000.0 / fps);

    // 2. 初始化 SWS 图像色彩空间转换（转为 RGB24 供 OpenGL 上传）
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

    // 3. 视频流式解码循环
    while (!m_stopFlag && av_read_frame(fmtCtx, packet) >= 0) {
        if (packet->stream_index == videoStreamIdx) {
            if (avcodec_send_packet(codecCtx, packet) == 0) {
                while (avcodec_receive_frame(codecCtx, frame) == 0) {
                    if (m_stopFlag) break;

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

                    // 打包成 VideoFrame 并发射给 UI
                    VideoFrame vFrame;
                    vFrame.width = width;
                    vFrame.height = height;
                    vFrame.pts = pts;
                    vFrame.rgbData.assign(rgbBuffer.begin(), rgbBuffer.end());

                    emit frameReady(vFrame);

                    // 【节奏控制】
                    // 暂时按视频本身帧率休眠（比如 25fps 则休眠 40ms，30fps 约 33ms）
                    // 稍后接入 AudioClock 音频时钟时，这里就会升级为精准的“追赶声音”逻辑！
                    QThread::msleep(defaultFrameDurationMs);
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