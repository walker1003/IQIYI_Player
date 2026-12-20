#include "NDIManager.h"
#include <QDebug>
#include <mutex>

#include <Processing.NDI.Lib.h>

#pragma comment(lib, "Processing.NDI.Lib.x64.lib")

struct NDIManager::NDIManagerPrivate {
    NDIlib_find_instance_t finder = nullptr;                            // NDI 局域网源发现器句柄
    NDIlib_send_instance_t sender = nullptr;                            // NDI 推流发送器句柄
    NDIlib_recv_instance_t receiver = nullptr;                          // NDI 拉流接收器句柄

    std::mutex sendMutex;                                               // 保护 sender 推流与销毁操作的互斥锁
    std::vector<uint8_t> rgbaSendBuffer;                                // 推流临时缓冲区 (用于将 3 字节 RGB24 补 Alpha 转为 4 字节 RGBA)
};

NDIManager::NDIManager(QObject* parent) : QThread(parent), d(new NDIManagerPrivate()) {
    qRegisterMetaType<std::vector<uint8_t>>("std::vector<uint8_t>");    // 注册元类型，确保像素与音频 vector 可跨线程信号槽传递

    if (!NDIlib_initialize()) {                                         // 全局初始化 NDI 运行库 (进程级初始化)
        qDebug() << "NDI SDK 初始化失败！";
    }
}

NDIManager::~NDIManager() {
    stopReceive();                                                      // 安全停止拉流线程与接收器
    stopSend();                                                         // 安全停止推流发送器

    if (d->finder) {
        NDIlib_find_destroy(d->finder);                                 // 销毁源发现器实例
        d->finder = nullptr;
    }

    NDIlib_destroy();                                                   // 释放 NDI SDK 全局资源
    delete d;
    d = nullptr;
}

QStringList NDIManager::findSources(int waitMs) {
    QStringList list;

    if (!d->finder) {
        NDIlib_find_create_t findDesc;                                  // 配置源发现器参数
        findDesc.show_local_sources = true;                             // 允许发现本机自己发出的 NDI 流 (方便单机回环测试)
        d->finder = NDIlib_find_create_v2(&findDesc);                   // 创建源发现器实例
    }
    if (!d->finder) return list;

    NDIlib_find_wait_for_sources(d->finder, waitMs);                    // 阻塞等待指定毫秒，让 mDNS 收集局域网广播源
    uint32_t count = 0;
    const NDIlib_source_t* sources = NDIlib_find_get_current_sources(d->finder, &count);    // 获取当前可用源数组

    for (uint32_t i = 0; i < count; ++i) {
        if (sources[i].p_ndi_name) {
            list.append(QString::fromUtf8(sources[i].p_ndi_name));
        }
    }
    return list;
}

bool NDIManager::startSend(const QString& streamName) {
    stopSend();

    std::lock_guard<std::mutex> locker(d->sendMutex);
    std::string nameStr = streamName.toUtf8().toStdString();

    NDIlib_send_create_t sendDesc;                                      // 配置发送器参数
    sendDesc.p_ndi_name = nameStr.c_str();                              // 设置局域网内可见的频道名称
    sendDesc.clock_video = false;                                       // 关闭 NDI 内部视频阻塞控速 (因播放器已自行控速，避免卡死 Qt 主界面)
    sendDesc.clock_audio = false;                                       // 关闭 NDI 内部音频阻塞控速

    d->sender = NDIlib_send_create(&sendDesc);                          // 创建 NDI 发送器
    return (d->sender != nullptr);
}

void NDIManager::stopSend() {
    std::lock_guard<std::mutex> locker(d->sendMutex);
    if (d->sender) {
        NDIlib_send_destroy(d->sender);                                 // 销毁发送器并停止广播
        d->sender = nullptr;
    }
}

void NDIManager::sendVideoFrame(const uint8_t* rgb24Data, int width, int height) {
    if (!rgb24Data || width <= 0 || height <= 0) return;

    std::lock_guard<std::mutex> locker(d->sendMutex);
    if (!d->sender) return;

    int totalPixels = width * height;                                   // 计算总像素数
    d->rgbaSendBuffer.resize(totalPixels * 4);                          // 按 4 字节/像素分配 RGBA 转换缓冲区

    const uint8_t* src = rgb24Data;                                     // 源 RGB24 读取指针
    uint8_t* dst = d->rgbaSendBuffer.data();                            // 目标 RGBA 写入指针
    for (int i = 0; i < totalPixels; ++i) {                             // NDI 原生支持 32 位 RGBA/BGRA，逐像素补全 Alpha 通道
        dst[0] = src[0];                                                // R 分量
        dst[1] = src[1];                                                // G 分量
        dst[2] = src[2];                                                // B 分量
        dst[3] = 255;                                                   // A 分量设为完全不透明 (255)
        src += 3;                                                       // 源指针步进 3 字节
        dst += 4;                                                       // 目标指针步进 4 字节
    }

    NDIlib_video_frame_v2_t videoFrame;                                 // 填充 NDI 视频帧结构
    videoFrame.xres = width;
    videoFrame.yres = height;
    videoFrame.FourCC = NDIlib_FourCC_type_RGBA;                        // 指定像素格式为 RGBA
    videoFrame.line_stride_in_bytes = width * 4;                        // 每行字节跨度 (宽 × 4 字节)
    videoFrame.p_data = d->rgbaSendBuffer.data();                       // 指向转换后的 RGBA 数据

    NDIlib_send_send_video_v2(d->sender, &videoFrame);                  // 发送视频帧至 NDI 网络
}

void NDIManager::sendAudioFrame(const uint8_t* pcm16Data, int bytesSize, int sampleRate, int channels) {
    if (!pcm16Data || bytesSize <= 0 || channels <= 0) return;

    std::lock_guard<std::mutex> locker(d->sendMutex);
    if (!d->sender) return;

    int numSamples = bytesSize / (channels * sizeof(int16_t));          // 计算单声道采样点数 (总字节 ÷ 声道数 ÷ 2字节)

    NDIlib_audio_frame_interleaved_16s_t audioFrame;                    // 使用 NDI 内置的 16-bit 交错音频帧结构
    audioFrame.sample_rate = sampleRate;                                // 音频采样率 (如 44100 / 48000)
    audioFrame.no_channels = channels;                                  // 声道数 (如 2)
    audioFrame.no_samples = numSamples;                                 // 样本数
    audioFrame.timecode = NDIlib_send_timecode_synthesize;              // 由 NDI SDK 自动合成音频时间戳
    audioFrame.reference_level = 0;                                     // 标准参考电平 (0 dB)
    audioFrame.p_data = reinterpret_cast<int16_t*>(const_cast<uint8_t*>(pcm16Data));    // 指向 16 位 PCM 数据

    NDIlib_util_send_send_audio_interleaved_16s(d->sender, &audioFrame);// 调用 NDI 工具函数自动转为内部浮平面格式发送
}

bool NDIManager::startReceive(const QString& sourceName) {
    stopReceive();

    if (!d->finder) findSources(500);                                   // 确保发现器已运行并刷新一次源列表

    uint32_t count = 0;
    const NDIlib_source_t* sources = NDIlib_find_get_current_sources(d->finder, &count);    // 获取最新源列表

    NDIlib_source_t targetSource;                                       // 用于存放匹配到的目标源结构
    bool found = false;
    for (uint32_t i = 0; i < count; ++i) {
        if (QString::fromUtf8(sources[i].p_ndi_name) == sourceName) {   // 按名称精确匹配目标源
            targetSource = sources[i];
            found = true;
            break;
        }
    }
    if (!found) {
        qDebug() << "未找到目标 NDI 源:" << sourceName;
        return false;
    }

    NDIlib_recv_create_v3_t recvDesc;                                   // 配置 NDI 接收器参数
    recvDesc.source_to_connect_to = targetSource;                       // 指定要连接的远程 NDI 源
    recvDesc.color_format = NDIlib_recv_color_format_RGBX_RGBA;         // 要求 SDK 自动解码并转为 RGBA/RGBX 交给我们
    recvDesc.bandwidth = NDIlib_recv_bandwidth_highest;                 // 使用最高画质带宽模式接收
    recvDesc.allow_video_fields = false;                                // 禁用隔行场扫描，仅接收逐行完整帧
    recvDesc.p_ndi_recv_name = "IQIYI_Player_Receiver";                 // 本端接收器标识名称

    d->receiver = NDIlib_recv_create_v3(&recvDesc);                     // 创建 NDI 接收器连接源
    if (!d->receiver) return false;

    m_stopRecvFlag = false;                                             // 复位拉流停止标志
    start();                                                            // 启动后台拉流线程执行 run()
    return true;
}

void NDIManager::stopReceive() {
    m_stopRecvFlag = true;
    wait();

    if (d->receiver) {
        NDIlib_recv_destroy(d->receiver);                               // 断开连接并销毁接收器
        d->receiver = nullptr;
    }
}

void NDIManager::run() {
    NDIlib_video_frame_v2_t videoFrame;                                 // 接收视频帧结构
    NDIlib_audio_frame_v2_t audioFrame;                                 // 接收音频帧结构 (NDI 默认为 FLTP 浮点平面格式)

    while (!m_stopRecvFlag && d->receiver) {                            // 拉流工作主循环
        switch (NDIlib_recv_capture_v2(d->receiver, &videoFrame, &audioFrame, nullptr, 100)) {  // 抓取音视频帧 (超时 100ms 避免退出卡死)

        case NDIlib_frame_type_video: {                                 // 收到视频帧
            int w = videoFrame.xres;
            int h = videoFrame.yres;
            if (w > 0 && h > 0 && videoFrame.p_data) {
                std::vector<uint8_t> rgb24(w * h * 3);                  // 分配播放器所需的 RGB24 目标缓冲区
                uint8_t* dst = rgb24.data();

                for (int y = 0; y < h; ++y) {                           // 按行遍历，同时处理 line_stride 内存对齐跨度
                    const uint8_t* rowSrc = videoFrame.p_data + y * videoFrame.line_stride_in_bytes;
                    for (int x = 0; x < w; ++x) {                       // 将 4 字节 RGBA/RGBX 剔除第 4 字节转换为 RGB24
                        dst[0] = rowSrc[0];                             // R 分量
                        dst[1] = rowSrc[1];                             // G 分量
                        dst[2] = rowSrc[2];                             // B 分量
                        rowSrc += 4;
                        dst += 3;
                    }
                }
                emit sigVideoReceived(std::move(rgb24), w, h);          // 通过移动语义高效抛出视频帧给播放器渲染
            }

            NDIlib_recv_free_video_v2(d->receiver, &videoFrame);        // 将视频帧内存归还给 NDI 内部缓冲池
            break;
        }

        case NDIlib_frame_type_audio: {                                 // 收到音频帧
            if (audioFrame.no_samples > 0 && audioFrame.no_channels > 0) {
                int totalSamples = audioFrame.no_samples * audioFrame.no_channels;  // 计算总样本数
                std::vector<uint8_t> pcmBytes(totalSamples * sizeof(int16_t));      // 分配 16 位 PCM 输出字节缓存

                NDIlib_audio_frame_interleaved_16s_t dstAudio;                      // 目标 16-bit 交错音频描述符
                dstAudio.reference_level = 0;                                       // 标准参考电平
                dstAudio.p_data = reinterpret_cast<int16_t*>(pcmBytes.data());      // 绑定输出缓冲区

                NDIlib_util_audio_to_interleaved_16s_v2(&audioFrame, &dstAudio);    // 调用 SDK 工具将浮点平面音频转为 S16 交错 PCM
                emit sigAudioReceived(std::move(pcmBytes), audioFrame.sample_rate, audioFrame.no_channels); // 抛出音频帧送入 SDL 播放
            }
            NDIlib_recv_free_audio_v2(d->receiver, &audioFrame);                    // 将音频帧内存归还给 NDI 内部缓冲池
            break;
        }

        default:                                                                    // 超时，元数据或其他控制帧则忽略并继续循环
            break;
        }
    }
}