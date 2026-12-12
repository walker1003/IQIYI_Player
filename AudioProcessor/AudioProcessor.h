#pragma once

#include <QThread>
#include <QString>
#include <vector>
#include <cstdint>
#include <atomic>
#include "audioprocessor_global.h"

// 封装音频帧结构体（支持深拷贝与跨线程信号槽传递）
struct AUDIOPROCESSOR_API AudioFrame {
    std::vector<uint8_t> pcmData; // PCM 数据深拷贝缓存
    int sampleRate = 44100;
    int channels = 2;
    double pts = 0.0;             // 时间戳（秒）
};

class AUDIOPROCESSOR_API AudioProcessor : public QThread {
    Q_OBJECT

public:
    explicit AudioProcessor(QObject* parent = nullptr);
    ~AudioProcessor() override;

    // 对外核心接口
    void playFile(const QString& filePath);
    void stop();
    void seek(double targetSec);

    // 外部可直接调用此接口推入 PCM 原始数据（内部进行帧复制/深拷贝）
    void pushPcmData(const uint8_t* data, int len);
    void pushAudioFrame(const AudioFrame& frame);

    // 拉取外部流（如 NDI）时，手动按指定采样率打开声卡准备播放
    void startExternalAudio(int sampleRate, int channels);

signals:
    // 解出音频帧后深拷贝发射出去（供外部模块/波形图/同步使用）
    void frameReady(const AudioFrame& frame);

protected:
    void run() override; // 后台解码工作线程

private:
    static void audioCallback(void* userdata, unsigned char* stream, int len);
    void readPcmData(unsigned char* stream, int len);

private:
    QString m_filePath;
    std::atomic<bool> m_stopFlag{ false };

    std::atomic<bool> m_seekReq{ false };
    std::atomic<double> m_seekTargetSec{ 0.0 };

    struct AudioDecoderPrivate;
    AudioDecoderPrivate* d;
};