#include "NDIManager.h"
#include <QDebug>
#include <mutex>

// 引入 NDI 核心库与工具库（包含 16-bit 音频转换工具）
#include <Processing.NDI.Lib.h>

#pragma comment(lib, "Processing.NDI.Lib.x64.lib")

struct NDIManager::NDIManagerPrivate {
    NDIlib_find_instance_t finder = nullptr;
    NDIlib_send_instance_t sender = nullptr;
    NDIlib_recv_instance_t receiver = nullptr;

    std::mutex sendMutex;
    std::vector<uint8_t> rgbaSendBuffer; // 用于将 RGB24 补 Alpha 转为 RGBA 推流
};

NDIManager::NDIManager(QObject* parent)
    : QThread(parent)
    , d(new NDIManagerPrivate())
{
    qRegisterMetaType<std::vector<uint8_t>>("std::vector<uint8_t>");

    if (!NDIlib_initialize()) {
        qDebug() << "NDI SDK 初始化失败！";
    }
}

NDIManager::~NDIManager() {
    stopReceive();
    stopSend();

    if (d->finder) {
        NDIlib_find_destroy(d->finder);
        d->finder = nullptr;
    }

    NDIlib_destroy();
    delete d;
    d = nullptr;
}

// =========================================================================
// 1. 局域网发现 NDI 源
// =========================================================================
QStringList NDIManager::findSources(int waitMs) {
    QStringList list;

    if (!d->finder) {
        NDIlib_find_create_t findDesc;
        findDesc.show_local_sources = true; // 允许发现本机发出的 NDI 流
        d->finder = NDIlib_find_create_v2(&findDesc);
    }
    if (!d->finder) return list;

    NDIlib_find_wait_for_sources(d->finder, waitMs);
    uint32_t count = 0;
    const NDIlib_source_t* sources = NDIlib_find_get_current_sources(d->finder, &count);

    for (uint32_t i = 0; i < count; ++i) {
        if (sources[i].p_ndi_name) {
            list.append(QString::fromUtf8(sources[i].p_ndi_name));
        }
    }
    return list;
}

// =========================================================================
// 2. NDI 推流 (Send)
// =========================================================================
bool NDIManager::startSend(const QString& streamName) {
    stopSend();

    std::lock_guard<std::mutex> locker(d->sendMutex);
    std::string nameStr = streamName.toUtf8().toStdString();

    NDIlib_send_create_t sendDesc;
    sendDesc.p_ndi_name = nameStr.c_str();
    // 播放器自身已经在控制帧率了，关闭 NDI 内部阻塞控速，防止卡住 Qt 主界面！
    sendDesc.clock_video = false;
    sendDesc.clock_audio = false;

    d->sender = NDIlib_send_create(&sendDesc);
    return (d->sender != nullptr);
}

void NDIManager::stopSend() {
    std::lock_guard<std::mutex> locker(d->sendMutex);
    if (d->sender) {
        NDIlib_send_destroy(d->sender);
        d->sender = nullptr;
    }
}

void NDIManager::sendVideoFrame(const uint8_t* rgb24Data, int width, int height) {
    if (!rgb24Data || width <= 0 || height <= 0) return;

    std::lock_guard<std::mutex> locker(d->sendMutex);
    if (!d->sender) return;

    // NDI 需要 32 位 RGBA/BGRA，把输入的 RGB24 (3字节) 转为 RGBA (4字节)
    int totalPixels = width * height;
    d->rgbaSendBuffer.resize(totalPixels * 4);

    const uint8_t* src = rgb24Data;
    uint8_t* dst = d->rgbaSendBuffer.data();
    for (int i = 0; i < totalPixels; ++i) {
        dst[0] = src[0]; // R
        dst[1] = src[1]; // G
        dst[2] = src[2]; // B
        dst[3] = 255;    // A (不透明)
        src += 3;
        dst += 4;
    }

    NDIlib_video_frame_v2_t videoFrame;
    videoFrame.xres = width;
    videoFrame.yres = height;
    videoFrame.FourCC = NDIlib_FourCC_type_RGBA;
    videoFrame.line_stride_in_bytes = width * 4;
    videoFrame.p_data = d->rgbaSendBuffer.data();

    NDIlib_send_send_video_v2(d->sender, &videoFrame);
}

void NDIManager::sendAudioFrame(const uint8_t* pcm16Data, int bytesSize, int sampleRate, int channels) {
    if (!pcm16Data || bytesSize <= 0 || channels <= 0) return;

    std::lock_guard<std::mutex> locker(d->sendMutex);
    if (!d->sender) return;

    int numSamples = bytesSize / (channels * sizeof(int16_t));

    // 使用 NDI 工具函数直接发送 16-bit 交错 PCM
    NDIlib_audio_frame_interleaved_16s_t audioFrame;
    audioFrame.sample_rate = sampleRate;
    audioFrame.no_channels = channels;
    audioFrame.no_samples = numSamples;
    audioFrame.timecode = NDIlib_send_timecode_synthesize;
    audioFrame.reference_level = 0;
    audioFrame.p_data = reinterpret_cast<int16_t*>(const_cast<uint8_t*>(pcm16Data));

    NDIlib_util_send_send_audio_interleaved_16s(d->sender, &audioFrame);
}

// =========================================================================
// 3. NDI 拉流 (Receive)
// =========================================================================
bool NDIManager::startReceive(const QString& sourceName) {
    stopReceive();

    if (!d->finder) findSources(500);

    uint32_t count = 0;
    const NDIlib_source_t* sources = NDIlib_find_get_current_sources(d->finder, &count);

    // 匹配选中的 NDI 源
    NDIlib_source_t targetSource;
    bool found = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (QString::fromUtf8(sources[i].p_ndi_name) == sourceName) {
            targetSource = sources[i];
            found = true;
            break;
        }
    }
    if (!found) {
        qDebug() << "未找到目标 NDI 源:" << sourceName;
        return false;
    }

    // 创建接收器：强制要求 NDI SDK 内部帮我们转成 RGBA/RGBX 返回
    NDIlib_recv_create_v3_t recvDesc;
    recvDesc.source_to_connect_to = targetSource;
    recvDesc.color_format = NDIlib_recv_color_format_RGBX_RGBA;
    recvDesc.bandwidth = NDIlib_recv_bandwidth_highest;
    recvDesc.allow_video_fields = false;
    recvDesc.p_ndi_recv_name = "IQIYI_Player_Receiver";

    d->receiver = NDIlib_recv_create_v3(&recvDesc);
    if (!d->receiver) return false;

    m_stopRecvFlag = false;
    start(); // 启动拉流线程
    return true;
}

void NDIManager::stopReceive() {
    m_stopRecvFlag = true;
    wait();

    if (d->receiver) {
        NDIlib_recv_destroy(d->receiver);
        d->receiver = nullptr;
    }
}

void NDIManager::run() {
    NDIlib_video_frame_v2_t videoFrame;
    NDIlib_audio_frame_v2_t audioFrame;

    while (!m_stopRecvFlag && d->receiver) {
        // 阻塞抓取帧（超时 100ms，避免卡死退出）
        switch (NDIlib_recv_capture_v2(d->receiver, &videoFrame, &audioFrame, nullptr, 100)) {

        case NDIlib_frame_type_video: {
            int w = videoFrame.xres;
            int h = videoFrame.yres;
            if (w > 0 && h > 0 && videoFrame.p_data) {
                // 将收到的 4 字节 RGBA/RGBX 剔除第 4 字节，转为 RGB24 给 OpenGL
                std::vector<uint8_t> rgb24(w * h * 3);
                uint8_t* dst = rgb24.data();

                for (int y = 0; y < h; ++y) {
                    const uint8_t* rowSrc = videoFrame.p_data + y * videoFrame.line_stride_in_bytes;
                    for (int x = 0; x < w; ++x) {
                        dst[0] = rowSrc[0]; // R
                        dst[1] = rowSrc[1]; // G
                        dst[2] = rowSrc[2]; // B
                        rowSrc += 4;
                        dst += 3;
                    }
                }
                emit sigVideoReceived(std::move(rgb24), w, h);
            }
            // 用完必须归还 NDI 缓存
            NDIlib_recv_free_video_v2(d->receiver, &videoFrame);
            break;
        }

        case NDIlib_frame_type_audio: {
            if (audioFrame.no_samples > 0 && audioFrame.no_channels > 0) {
                int totalSamples = audioFrame.no_samples * audioFrame.no_channels;
                std::vector<uint8_t> pcmBytes(totalSamples * sizeof(int16_t));

                // 用 NDI 工具函数把浮平面音频转为 16-bit 交错 PCM
                NDIlib_audio_frame_interleaved_16s_t dstAudio;
                dstAudio.reference_level = 0;
                dstAudio.p_data = reinterpret_cast<int16_t*>(pcmBytes.data());

                NDIlib_util_audio_to_interleaved_16s_v2(&audioFrame, &dstAudio);

                emit sigAudioReceived(std::move(pcmBytes), audioFrame.sample_rate, audioFrame.no_channels);
            }
            NDIlib_recv_free_audio_v2(d->receiver, &audioFrame);
            break;
        }

        default:
            break;
        }
    }
}