#pragma once

#include <QThread>
#include <QString>
#include <vector>
#include <cstdint>
#include <atomic>
#include "videoprocessor_global.h"

struct VIDEOPROCESSOR_API VideoFrame {              // 封装传递给 OpenGL 渲染的视频帧
    std::vector<uint8_t> rgbData;
    int width = 0;
    int height = 0;
    double pts = 0.0;                               // 当前帧显示时间戳 (秒)
};

class VIDEOPROCESSOR_API VideoProcessor : public QThread {
    Q_OBJECT

public:
    explicit VideoProcessor(QObject* parent = nullptr);
    ~VideoProcessor() override;

    void playFile(const QString& filePath);
    void stop();

    void seek(double targetSec);                    // 跳转到指定秒数

    double getDuration() const { return m_durationSec.load(); }

    void pushVideoFrame(const VideoFrame& frame);   // 接收外部封装好的 VideoFrame 对象
    void pushRgbData(const uint8_t* data, int size, int width, int height, double pts = 0.0);   // 接收外部 RGB24 原始字节流

signals:
    void frameReady(const VideoFrame& frame);       // 帧就绪信号：抛出深拷贝后的视频帧给 UI 线程 OpenGL 渲染

    void sigDurationChanged(double totalSec);

protected:
    void run() override;                            // 负责 FFmpeg 解封装、软解码与转 RGB

private:
    QString m_filePath;
    std::atomic<bool> m_stopFlag{ false };          // 线程停止请求标志位

    std::atomic<bool> m_seekReq{ false };           // Seek 跳转请求标志位
    std::atomic<double> m_seekTargetSec{ 0.0 };     // Seek 目标时间戳 (单位：秒)
    std::atomic<double> m_durationSec{ 0.0 };

    struct VideoDecoderPrivate;
    VideoDecoderPrivate* d;                         // 私有实现指针
};