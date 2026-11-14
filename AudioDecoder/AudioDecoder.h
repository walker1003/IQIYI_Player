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

protected:
    void run() override; // 后台解码工作线程

private:
    // SDL 回调：纯 C 风格指针，用 void* 代替 Uint8*，完全不需要 SDL.h
    static void audioCallback(void* userdata, unsigned char* stream, int len);
    void readPcmData(unsigned char* stream, int len);

private:
    QString m_filePath;
    std::atomic<bool> m_stopFlag{ false };

    // 使用 PIMPL 模式或者内部结构体指针来隐藏 SDL/互斥锁等私有底层变量
    // 这里使用一个内部实现指针，彻底隔绝外部头文件依赖
    struct AudioDecoderPrivate;
    AudioDecoderPrivate* d;
};