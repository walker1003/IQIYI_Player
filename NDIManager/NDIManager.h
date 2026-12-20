#pragma once

#include <QThread>
#include <QString>
#include <QStringList>
#include <vector>
#include <cstdint>
#include <atomic>
#include "ndimanager_global.h"

class NDIMANAGER_API NDIManager : public QThread {
    Q_OBJECT
public:
    explicit NDIManager(QObject* parent = nullptr);
    ~NDIManager() override;

    QStringList findSources(int waitMs = 1000);                                                 // 扫描局域网内可用的 NDI 源名称列表 (waitMs 为扫描超时毫秒数)

    bool startSend(const QString& streamName = "IQIYI_Player_NDI");                             // 启动 NDI 推流发送器 (广播本机音视频流)
    void stopSend();                                                                            // 停止 NDI 推流并释放发送器

    void sendVideoFrame(const uint8_t* rgb24Data, int width, int height);                       // 推送一帧视频 (接收播放器内部的 RGB24 数据并转 RGBA 发出)
    void sendAudioFrame(const uint8_t* pcm16Data, int bytesSize, int sampleRate, int channels); // 推送一帧音频 (接收 16 位交错 PCM 数据)

    bool startReceive(const QString& sourceName);                                               // 连接指定名称的 NDI 源并开启后台拉流线程
    void stopReceive();                                                                         // 停止拉流线程并断开接收器连接

signals:
    void sigVideoReceived(std::vector<uint8_t> rgb24Data, int width, int height);               // 拉流视频帧就绪信号(已自动剔除 Alpha 转为 RGB24)
    void sigAudioReceived(std::vector<uint8_t> pcm16Data, int sampleRate, int channels);        // 拉流音频帧就绪信号 (已转为 16 位交错 PCM)


protected:
    void run() override;                                                                        // 拉流工作线程入口：循环抓取网络音视频帧

private:
    std::atomic<bool> m_stopRecvFlag{ false };                                                  // 拉流线程停止请求标志位
    struct NDIManagerPrivate;
    NDIManagerPrivate* d;                                                                       // 私有实现指针
};