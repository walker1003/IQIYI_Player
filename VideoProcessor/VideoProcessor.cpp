#include "VideoProcessor.h"
#include <QDebug>
#include <chrono>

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

struct VideoProcessor::VideoDecoderPrivate {
    
};

VideoProcessor::VideoProcessor(QObject* parent) : QThread(parent), d(new VideoDecoderPrivate()) {
    qRegisterMetaType<VideoFrame>("VideoFrame");                                // 注册元类型，确保跨线程信号槽传递 VideoFrame 不报错
}

VideoProcessor::~VideoProcessor() {
    stop();
    wait();
    delete d;
    d = nullptr;
}

void VideoProcessor::playFile(const QString& filePath) {
    stop();
    wait();

    m_filePath = filePath;
    m_stopFlag = false;
    m_seekReq = false;
    m_durationSec = 0.0;
    start();                                                                    // 启动后台线程执行 run()
}

void VideoProcessor::stop() {
    m_stopFlag = true;
}

void VideoProcessor::seek(double targetSec) {
    if (targetSec < 0.0) targetSec = 0.0;                                       // 边界保护，防止负时间跳转
    m_seekTargetSec = targetSec;                                                // 写入目标时间点
    m_seekReq = true;                                                           // 置位请求标志，由 run() 线程在安全点异步处理
}

void VideoProcessor::pushVideoFrame(const VideoFrame& frame) {
    if (frame.rgbData.empty() || frame.width <= 0 || frame.height <= 0) return;

    VideoFrame copiedFrame = frame;                                             // 执行深拷贝保证跨线程安全
    emit frameReady(copiedFrame);                                               // 发射给 OpenGL 渲染控件
}

void VideoProcessor::pushRgbData(const uint8_t* data, int size, int width, int height, double pts) {
    if (!data || size <= 0 || width <= 0 || height <= 0) return;

    VideoFrame vFrame;
    vFrame.width = width;
    vFrame.height = height;
    vFrame.pts = pts;
    vFrame.rgbData.assign(data, data + size);

    emit frameReady(vFrame);                                                    // 发射信号通知 UI 刷新画面
}

void VideoProcessor::run() {
    AVFormatContext* fmtCtx = nullptr;                                          // 解封装上下文
    AVCodecContext* codecCtx = nullptr;                                         // 视频解码器上下文
    SwsContext* swsCtx = nullptr;                                               // 像素格式转换上下文
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    AVFrame* frameRGB = nullptr;                                                // 转换后的 RGB24 目标帧结构

    std::string pathStr = m_filePath.toStdString();
    if (avformat_open_input(&fmtCtx, pathStr.c_str(), nullptr, nullptr) != 0) { // 打开媒体文件头
        qDebug() << "VideoProcessor: 无法打开文件:" << m_filePath;
        return;
    }

    if (avformat_find_stream_info(fmtCtx, nullptr) < 0) {                       // 读取并探测流详细信息
        avformat_close_input(&fmtCtx);
        return;
    }

    int videoStreamIdx = -1;                                                    // 查找最佳视频流索引
    for (unsigned int i = 0; i < fmtCtx->nb_streams; ++i) {
        if (fmtCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
            videoStreamIdx = i;
            break;
        }
    }

    if (videoStreamIdx == -1) {
        qDebug() << "VideoProcessor: 未找到视频流";
        avformat_close_input(&fmtCtx);
        return;
    }

    AVStream* videoStream = fmtCtx->streams[videoStreamIdx];                    // 获取视频流对象

    double totalSec = 0.0;                                                      // 提取并换算媒体总时长 (秒)
    if (fmtCtx->duration != AV_NOPTS_VALUE) {
        totalSec = fmtCtx->duration / static_cast<double>(AV_TIME_BASE);        // 优先从容器获取
    }
    else if (videoStream->duration != AV_NOPTS_VALUE) {
        totalSec = videoStream->duration * av_q2d(videoStream->time_base);      // 按视频流时间基准换算
    }

    m_durationSec = totalSec;
    emit sigDurationChanged(totalSec);

    AVCodecParameters* codecPar = videoStream->codecpar;                        // 获取编解码参数
    const AVCodec* codec = avcodec_find_decoder(codecPar->codec_id);            // 查找对应的视频解码器
    if (!codec) {
        avformat_close_input(&fmtCtx);
        return;
    }

    codecCtx = avcodec_alloc_context3(codec);                                   // 分配解码器上下文
    avcodec_parameters_to_context(codecCtx, codecPar);                          // 拷贝视频参数到上下文
    if (avcodec_open2(codecCtx, codec, nullptr) < 0) {                          // 初始化并打开解码器
        avcodec_free_context(&codecCtx);
        avformat_close_input(&fmtCtx);
        return;
    }

    AVRational frameRate = av_guess_frame_rate(fmtCtx, videoStream, nullptr);   // 估算视频帧率
    double fps = (frameRate.num && frameRate.den) ? av_q2d(frameRate) : 25.0;
    int64_t defaultFrameDurationMs = (int64_t)(1000.0 / fps);                   // 计算单帧理论播放间隔 (毫秒)

    int width = codecCtx->width;
    int height = codecCtx->height;

    swsCtx = sws_getContext(                                                    // 初始化图像格式转换器 (YUV -> RGB24)
        width, height, codecCtx->pix_fmt,
        width, height, AV_PIX_FMT_RGB24,
        SWS_BILINEAR, nullptr, nullptr, nullptr
    );

    packet = av_packet_alloc();
    frame = av_frame_alloc();
    frameRGB = av_frame_alloc();                                                // 分配目标 RGB 帧结构

    int numBytes = av_image_get_buffer_size(AV_PIX_FMT_RGB24, width, height, 1);// 计算 1 字节紧凑对齐下的所需字节数
    std::vector<uint8_t> rgbBuffer(numBytes);                                   // 分配存放转换后图像的连续内存

    av_image_fill_arrays(                                                       // 将 rgbBuffer 绑定到 frameRGB 的指针与步长数组
        frameRGB->data, frameRGB->linesize, rgbBuffer.data(),
        AV_PIX_FMT_RGB24, width, height, 1
    );

    bool isEof = false;
    bool isSeeking = false;                                                     // 是否处于 Seek 后过滤关键帧阶段
    double seekTargetTime = 0.0;                                                // 本次 Seek 的精确目标时间点 (秒)

    while (!m_stopFlag) {
        if (m_seekReq) {                                                        // 响应外部 Seek 请求
            seekTargetTime = m_seekTargetSec.load();
            int64_t targetTimestamp = (int64_t)(seekTargetTime / av_q2d(videoStream->time_base));

            if (av_seek_frame(fmtCtx, videoStreamIdx, targetTimestamp, AVSEEK_FLAG_BACKWARD) >= 0) {    // 向后查找最近 I 关键帧，防止花屏
                avcodec_flush_buffers(codecCtx);                                // 冲刷解码器内部旧参考帧缓存
                isEof = false;
                isSeeking = true;                                               // 开启精准过滤，丢弃 I 帧到目标时间点之间的过渡帧
            }
            m_seekReq = false;                                                  // 复位跳转标志
        }

        if (isEof) {                                                            // 文件播完后保留线程等待回拖 Seek 或停止
            QThread::msleep(10);
            continue;
        }

        auto startTime = std::chrono::steady_clock::now();                      // 记录单帧开始解码的时刻 (用于扣除解码耗时)

        int ret = av_read_frame(fmtCtx, packet);                                // 从容器读取一包压缩数据
        if (ret < 0) {
            if (ret == AVERROR_EOF) isEof = true;
            continue;
        }

        if (packet->stream_index == videoStreamIdx) {
            if (avcodec_send_packet(codecCtx, packet) == 0) {
                while (avcodec_receive_frame(codecCtx, frame) == 0) {
                    if (m_stopFlag || m_seekReq) break;                         // 若此时收到停止或新 Seek，立刻中断

                    double pts = 0.0;                                           // 计算当前帧显示时间戳 (秒)
                    if (frame->pts != AV_NOPTS_VALUE) {
                        pts = frame->pts * av_q2d(videoStream->time_base);
                    }

                    if (isSeeking) {                                            // 精准 Seek 过滤逻辑
                        if (pts < seekTargetTime) {
                            continue;                                           // 还没追上目标时间：只解码建立参考帧但不转换渲染，避免进度条回弹
                        }
                        else {
                            isSeeking = false;                                  // 已精准到达目标时间点，恢复正常渲染输出
                        }
                    }

                    sws_scale(                                                  // 执行色彩空间转换 (YUV -> RGB24)
                        swsCtx, (const uint8_t* const*)frame->data, frame->linesize,
                        0, height, frameRGB->data, frameRGB->linesize
                    );

                    pushRgbData(rgbBuffer.data(), numBytes, width, height, pts);// 深拷贝像素数据并发射给 OpenGL 渲染

                    auto endTime = std::chrono::steady_clock::now();            // 记录解码与转换结束时刻
                    int64_t decodeCostMs = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count();  // 计算本帧消耗的毫秒数

                    int64_t sleepMs = defaultFrameDurationMs - decodeCostMs;    // 扣除解码耗时后的真实应休眠时间
                    if (sleepMs > 0) {                                          // 若还有剩余等待时间，分段微休眠 (支持中途被 Seek 瞬间打断)
                        int64_t elapsed = 0;
                        while (elapsed < sleepMs && !m_stopFlag && !m_seekReq) {
                            QThread::msleep(2);
                            elapsed += 2;
                        }
                    }

                    startTime = std::chrono::steady_clock::now();               // 重置下一帧计时起点 (应对一包解出多帧的情况)
                }
            }
        }
        av_packet_unref(packet);                                                // 释放数据包引用计数
    }

    av_frame_free(&frameRGB);
    av_frame_free(&frame);
    av_packet_free(&packet);
    sws_freeContext(swsCtx);                                                    // 释放图像转换上下文
    avcodec_free_context(&codecCtx);                                            // 释放解码器上下文
    avformat_close_input(&fmtCtx);                                              // 关闭媒体输入并释放解封装上下文
}