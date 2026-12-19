#pragma once

#include <QThread>
#include <QString>
#include <vector>
#include <cstdint>
#include <atomic>
#include "audioprocessor_global.h"

struct AUDIOPROCESSOR_API AudioFrame {  // 音频帧结构体（支持深拷贝与跨线程信号槽传递）
    std::vector<uint8_t> pcmData;       // PCM 原始音频数据缓存
    int sampleRate = 44100;             // 采样率
    int channels = 2;                   // 声道数
    double pts = 0.0;                   // 时间戳（秒）
};

class AUDIOPROCESSOR_API AudioProcessor : public QThread {
    Q_OBJECT

public:
    explicit AudioProcessor(QObject* parent = nullptr);     // 构造函数
    ~AudioProcessor() override;                             // 析构函数

    void playFile(const QString& filePath);                 // 播放
    void stop();                                            // 停止
    void seek(double targetSec);                            // 进度跳转

    void pushPcmData(const uint8_t* data, int len);         // 推流接口：接收外部 PCM 字节流 (内部深拷贝入队)
    void pushAudioFrame(const AudioFrame& frame);           // 推流接口：接收外部封装好的 AudioFrame 对象

    void startExternalAudio(int sampleRate, int channels);  // 外部流模式 (如 NDI 拉流)：按指定采样率直接开启声卡

signals:
    void frameReady(const AudioFrame& frame);               // 音频帧就绪信号 (发射深拷贝帧给外部模块/波形/推流)

protected:
    void run() override;                                    // 解码工作线程

private:
    static void audioCallback(void* userdata, unsigned char* stream, int len);  // SDL 硬件拉取数据静态回调
    void readPcmData(unsigned char* stream, int len);       // 从内部 PCM 队列读取数据填充至声卡流

private:
    QString m_filePath;                                     // 当前播放的文件路径
    std::atomic<bool> m_stopFlag{ false };                  // 线程停止请求标志位

    std::atomic<bool> m_seekReq{ false };                   // Seek 跳转请求标志位
    std::atomic<double> m_seekTargetSec{ 0.0 };             // Seek 目标时间戳 (单位：秒)

    struct AudioDecoderPrivate;
    AudioDecoderPrivate* d;                                 // 私有实现指针
};