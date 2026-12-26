#pragma once

#include <QObject>                                              // Qt 对象基类 (支持信号槽)
#include <QString>                                              // Qt 字符串类
#include <vector>                                               // 标准动态数组
#include <cstdint>                                              // 标准定长整型
#include "videoprocessor_global.h"                              // 动态库导入导出宏定义

struct VideoFrame {                                             // 视频帧结构体 (避免导出宏引起的 C4251 警告)
    std::vector<uint8_t> rgbaData;                              // RGBA 像素数据缓冲区 (每像素 4 字节，直接对齐 GL_RGBA)
    int width = 0;                                              // 视频宽度
    int height = 0;                                             // 视频高度
    double pts = 0.0;                                           // 显示时间戳 (单位：秒)
};

struct VideoAudioFrame {                                        // 视频伴音帧结构体 (命名区分于 AudioProcessor::AudioFrame 防重定义)
    std::vector<uint8_t> pcmData;                               // S16 交错 PCM 音频数据
    int sampleRate = 44100;                                     // 采样率 (44.1kHz)
    int channels = 2;                                           // 声道数 (双声道立体声)
    double pts = 0.0;                                           // 显示时间戳 (单位：秒)
};

class VIDEOPROCESSOR_API VideoProcessor : public QObject {      // 自包含视频播放引擎：双流解封装 + 双队列解码 + 推流与音画同步
    Q_OBJECT

public:
    explicit VideoProcessor(QObject* parent = nullptr);         // 构造函数
    ~VideoProcessor() override;                                 // 析构函数

    void playFile(const QString& filePath);                     // 播放视频文件 (自动兼顾有音频与无音频视频)
    void stop();                                                // 停止播放并清理全线程与声卡
    void seek(double targetSec);                                // 跳转到指定秒数 (音视频同时精确跳转对齐)
    void setPaused(bool paused);                                // 暂停或恢复播放 (同步冻结声卡、渲染与推流信号)

    double getDuration() const;                                 // 获取当前视频总时长 (单位：秒)

    void pushRgbaData(const uint8_t* data, int size, int width, int height, double pts = 0.0); // 预留外部推流上屏接口

signals:
    void frameReady(const VideoFrame& frame);                   // 视频帧就绪信号 (供 OpenGL 渲染及 NDI/RTSP/RTMP 视频推流)
    void audioFrameReady(const VideoAudioFrame& frame);         // 【新增】音频帧就绪信号 (按播放节拍抛出，供 NDI/RTSP/RTMP 音频推流)
    void sigDurationChanged(double totalSec);                   // 成功解析出媒体总时长信号 (单位：秒)
    void sigVideoFinished();                                    // 视频全部播放结束信号

private:
    void demuxLoop();                                           // 线程 1：解封装线程 (分发音视频压缩包)
    void audioDecodeLoop();                                     // 线程 2：音频解码线程 (转 S16 PCM 送入 audioFrameQueue)
    void audioOutputLoop();                                     // 线程 3：【新增】音频输出线程 (匀速喂声卡并按节拍发射 audioFrameReady)
    void videoDecodeLoop();                                     // 线程 4：视频解码线程 (转 RGBA 送入 videoFrameQueue)
    void videoRenderLoop();                                     // 线程 5：视频渲染线程 (按时钟同步后发射 frameReady)

    static void sdlAudioCallback(void* userdata, unsigned char* stream, int len); // SDL 声卡硬件拉取静态回调
    void fillAudioStream(unsigned char* stream, int len);       // 从浅水位 PCM 缓冲拷贝数据至声卡并更新硬件时钟

private:
    struct VideoProcessorPrivate;                               // PIMPL 前置声明：向外部头文件彻底隐藏 FFmpeg 与 SDL 依赖
    VideoProcessorPrivate* d;                                   // 私有实现指针
};