#include "ImageProcessor.h"
#include <QDebug>
#include <QScopeGuard>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>
}

ImageFrame ImageProcessor::decode(const QString& filePath) {
    ImageFrame result;                               // 返回结果对象
    AVFormatContext* fmtCtx = nullptr;               // 解封装上下文
    AVCodecContext* codecCtx = nullptr;              // 解码器上下文
    SwsContext* swsCtx = nullptr;                    // 像素格式转换上下文
    AVPacket* packet = nullptr;                      // 压缩数据包
    AVFrame* frame = nullptr;                        // 解压后原始帧

    auto cleanup = qScopeGuard([&] {                 // 函数退出时自动按序释放所有已分配的 FFmpeg 资源
        if(frame) av_frame_free(&frame);             // 释放帧
        if(packet) av_packet_free(&packet);          // 释放数据包
        if(swsCtx) sws_freeContext(swsCtx);          // 释放转换上下文
        if(codecCtx) avcodec_free_context(&codecCtx);// 释放解码器上下文
        if(fmtCtx) avformat_close_input(&fmtCtx);    // 关闭输入并释放解封装上下文
    });

    if (avformat_open_input(&fmtCtx, filePath.toUtf8().constData(), nullptr, nullptr) != 0) {
        qDebug() << "ImageProcessor: 打开文件失败:" << filePath;
        return result;                                // 失败直接返回，qScopeGuard 会自动安全清理
    }

    if (avformat_find_stream_info(fmtCtx, nullptr) < 0) return result;                                     // 读取并探测流信息

    const AVCodec* codec = nullptr;
    int streamIdx = av_find_best_stream(fmtCtx, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);                    // 自动查找图像流及解码器
    if (streamIdx < 0 || !codec) return result;       // 未找到流或无可用解码器则返回

    codecCtx = avcodec_alloc_context3(codec);         // 分配解码器上下文
    if (!codecCtx) return result;                     // 分配失败则返回
    if (avcodec_parameters_to_context(codecCtx, fmtCtx->streams[streamIdx]->codecpar) < 0) return result; // 拷贝流参数
    if (avcodec_open2(codecCtx, codec, nullptr) < 0) return result;                                       // 打开解码器

    packet = av_packet_alloc();                       // 分配压缩数据包内存
    frame = av_frame_alloc();                         // 分配解码帧内存
    if (!packet || !frame) return result;             // 内存分配校验

    while (av_read_frame(fmtCtx, packet) >= 0) {
        if (packet->stream_index == streamIdx) {
            if (avcodec_send_packet(codecCtx, packet) == 0) {
                if (avcodec_receive_frame(codecCtx, frame) == 0) {
                    result.width = frame->width;
                    result.height = frame->height;
                    result.rgbaData.resize(result.width * result.height * 4);

                    swsCtx = sws_getContext(                                                               // 转成标准 RGBA 格式供 OpenGL 上传
                        result.width, result.height, (AVPixelFormat)frame->format,
                        result.width, result.height, AV_PIX_FMT_RGBA,
                        SWS_BILINEAR, nullptr, nullptr, nullptr
                    );

                    if (swsCtx) {
                        unsigned char* dstData[4] = { result.rgbaData.data(), nullptr, nullptr, nullptr };
                        int dstLinesize[4] = { result.width * 4, 0, 0, 0 };
                        sws_scale(swsCtx, frame->data, frame->linesize, 0, result.height, dstData, dstLinesize); // 转为 RGBA
                        
                        result.isValid = true;
                        break;
                    }
                }
            }
        }
        av_packet_unref(packet);                      // 重置数据包引用计数，准备下次读取
    }

    return result;                                    // 返回结果 (离开作用域自动执行 cleanup)
}