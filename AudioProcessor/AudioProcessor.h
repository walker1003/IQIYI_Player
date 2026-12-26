#pragma once

#include <QObject>                                              // Qt 对象基类 (支持信号槽)
#include <QString>                                              // Qt 字符串类
#include <vector>                                               // 标准动态数组
#include <cstdint>                                              // 标准定长整型
#include "audioprocessor_global.h"                              // 动态库导入导出宏定义

struct AudioFrame {                                             // 纯数据音频帧结构体 (无需导出宏，避免 C4251 警告)
    std::vector<uint8_t> pcmData;                               // PCM 原始音频数据缓存 (S16 交错格式)
    int sampleRate = 44100;                                     // 采样率 (默认 44.1kHz)
    int channels = 2;                                           // 声道数 (默认双声道立体声)
    double pts = 0.0;                                           // 当前音频帧时间戳 (单位：秒)
};

class AUDIOPROCESSOR_API AudioProcessor : public QObject {      // 纯音频播放引擎：解封装 + PacketQueue + FrameQueue + SDL 输出
    Q_OBJECT

public:
    explicit AudioProcessor(QObject* parent = nullptr);         // 构造函数 (按子系统初始化 SDL 音频)
    ~AudioProcessor() override;                                 // 析构函数 (安全停止线程并释放资源)

    void playFile(const QString& filePath);                     // 播放指定本地音频文件 (如 mp3/wav/flac)
    void stop();                                                // 停止播放并关闭声卡与内部线程
    void seek(double targetSec);                                // 跳转到指定秒数 (清空双队列并精确重对齐)
    void setPaused(bool paused);                                // 暂停或恢复音频播放

    double getDuration() const;                                 // 获取当前音频总时长 (单位：秒)

    void startExternalAudio(int sampleRate, int channels);      // 外部流模式 (如 NDI 拉流)：按指定采样率直接开启声卡
    void pushPcmData(const uint8_t* data, int len);             // 外部推流接口：接收 PCM 字节流 (内部深拷贝送入 SDL 播放)
    void pushAudioFrame(const AudioFrame& frame);               // 外部推流接口：接收封装好的 AudioFrame 对象

signals:
    void frameReady(const AudioFrame& frame);                   // 音频帧就绪信号 (按播放节奏抛出，供 NDI 推流或波形图使用)
    void sigDurationChanged(double totalSec);                   // 成功解析出音频总时长信号 (单位：秒)
    void sigPositionChanged(double currentSec);                 // 当前实时播放进度信号 (单位：秒，用于更新纯音频进度条/倒计时)
    void sigAudioFinished();                                    // 音频全部播放完毕信号

private:
    void demuxLoop();                                           // 线程 1：解封装线程，读取音频包送入 PacketQueue
    void decodeLoop();                                          // 线程 2：解码线程，重采样转为 S16 PCM 送入 FrameQueue
    void outputLoop();                                          // 线程 3：输出线程，从 FrameQueue 取出帧发射信号并喂给 SDL

    static void sdlAudioCallback(void* userdata, unsigned char* stream, int len); // SDL 硬件拉取静态回调
    void fillAudioStream(unsigned char* stream, int len);       // 从 PCM 缓冲拷贝数据至声卡并计算实时播放时钟

private:
    struct AudioProcessorPrivate;                               // PIMPL 前置声明：向外部头文件彻底隐藏 FFmpeg 与 SDL 依赖
    AudioProcessorPrivate* d;                                   // 私有实现指针
};