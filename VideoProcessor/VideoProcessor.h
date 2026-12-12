#pragma once

#include <QThread>
#include <QString>
#include <vector>
#include <cstdint>
#include <atomic>
#include "videoprocessor_global.h"

// 封装传递给 OpenGL 渲染的视频帧
struct VIDEOPROCESSOR_API VideoFrame {
    std::vector<uint8_t> rgbData;
    int width = 0;
    int height = 0;
    double pts = 0.0; // 当前帧的时间戳（秒）
};

class VIDEOPROCESSOR_API VideoProcessor : public QThread {
    Q_OBJECT

public:
    explicit VideoProcessor(QObject* parent = nullptr);
    ~VideoProcessor() override;

    // 对外接口
    void playFile(const QString& filePath);
    void stop();

    // 跳转到指定秒数（例如 12.5 秒）
    void seek(double targetSec);

    // 随时获取当前视频总时长（秒）
    double getDuration() const { return m_durationSec.load(); }

    // 帧复制推流接口，允许外部模块直接推入视频帧（内部深拷贝并发射渲染）
    void pushVideoFrame(const VideoFrame& frame);
    void pushRgbData(const uint8_t* data, int size, int width, int height, double pts = 0.0);

signals:
    // 每解出一帧，就将此帧抛给 UI 线程中的 OpenGL 进行渲染
    void frameReady(const VideoFrame& frame);

    // 成功解析出媒体总时长时抛出（秒）
    void sigDurationChanged(double totalSec);

protected:
    void run() override; // 负责后台解封装、视频软解码、转 RGB

private:
    QString m_filePath;
    std::atomic<bool> m_stopFlag{ false };

    // Seek 跳转请求标志位与目标时间戳
    std::atomic<bool> m_seekReq{ false };
    std::atomic<double> m_seekTargetSec{ 0.0 };

    // 保存媒体总时长
    std::atomic<double> m_durationSec{ 0.0 };

    struct VideoDecoderPrivate;
    VideoDecoderPrivate* d;
};