#pragma once

#include <QThread>
#include <QString>
#include <atomic>
#include "audiodecoder_global.h"

class AUDIODECODER_API AudioDecoder : public QThread {
    Q_OBJECT

public:
    explicit AudioDecoder(QObject* parent = nullptr);
    ~AudioDecoder() override;

    // 对外核心接口
    void playFile(const QString& filePath);
    void stop();

    // 【新增】跳转到指定秒数（例如 35.5 表示跳转到 35.5 秒）
    void seek(double targetSec);

protected:
    void run() override; // 后台解码工作线程

private:
    // SDL 回调：纯 C 风格指针，用 void* 代替 Uint8*，完全不需要 SDL.h
    static void audioCallback(void* userdata, unsigned char* stream, int len);
    void readPcmData(unsigned char* stream, int len);

private:
    QString m_filePath;
    std::atomic<bool> m_stopFlag{ false };

    // 【新增】Seek 请求状态与目标时间
    std::atomic<bool> m_seekReq{ false };
    std::atomic<double> m_seekTargetSec{ 0.0 };

    struct AudioDecoderPrivate;
    AudioDecoderPrivate* d;
};