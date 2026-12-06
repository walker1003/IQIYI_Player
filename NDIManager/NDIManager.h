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

    // ==================== 1. 局域网 NDI 源搜索 ====================
    // 搜索局域网内可用的 NDI 源名称列表 (waitMs 为扫描等待毫秒数)
    QStringList findSources(int waitMs = 1000);

    // ==================== 2. NDI 推流 (Sender) ====================
    bool startSend(const QString& streamName = "IQIYI_Player_NDI");
    void stopSend();
    // 推送一帧视频（接收播放器当前的 RGB24 数据）
    void sendVideoFrame(const uint8_t* rgb24Data, int width, int height);
    // 推送一帧音频（接收播放器当前的 16位交错 PCM 数据）
    void sendAudioFrame(const uint8_t* pcm16Data, int bytesSize, int sampleRate, int channels);

    // ==================== 3. NDI 拉流 (Receiver) ====================
    bool startReceive(const QString& sourceName);
    void stopReceive();

signals:
    // 拉取到视频帧时发出（已自动转为播放器所需的 RGB24）
    void sigVideoReceived(std::vector<uint8_t> rgb24Data, int width, int height);
    // 拉取到音频帧时发出（已自动转为 16位交错 PCM）
    void sigAudioReceived(std::vector<uint8_t> pcm16Data, int sampleRate, int channels);

protected:
    void run() override; // 拉流工作线程

private:
    std::atomic<bool> m_stopRecvFlag{ false };
    struct NDIManagerPrivate;
    NDIManagerPrivate* d;
};