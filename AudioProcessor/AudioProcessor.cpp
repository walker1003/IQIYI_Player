#include "AudioProcessor.h"
#include "PacketQueue.h"                                        // 引入压缩包队列
#include "FrameQueue.h"                                         // 引入单文件通用帧队列模板
#include <QDebug>                                               // Qt 调试日志
#include <thread>                                               // C++11 标准线程
#include <atomic>                                               // 原子操作变量
#include <mutex>                                                // 互斥锁
#include <condition_variable>                                   // 条件变量
#include <chrono>                                               // 时间库

#define SDL_MAIN_HANDLED                                        // 防止 SDL 劫持 main 入口
#include <SDL.h>                                                // SDL2 音频输出核心头文件

extern "C" {
#include <libavformat/avformat.h>                               // FFmpeg 解封装
#include <libavcodec/avcodec.h>                                 // FFmpeg 编解码
#include <libswresample/swresample.h>                           // FFmpeg 音频重采样
#include <libavutil/opt.h>                                      // 参数工具
#include <libavutil/channel_layout.h>                           // 声道布局
}

#pragma comment(lib, "avformat.lib")                            // 自动链接 FFmpeg 解封装库
#pragma comment(lib, "avcodec.lib")                             // 自动链接 FFmpeg 编解码库
#pragma comment(lib, "avutil.lib")                              // 自动链接 FFmpeg 工具库
#pragma comment(lib, "swresample.lib")                          // 自动链接 FFmpeg 音频重采样库
#pragma comment(lib, "SDL2.lib")                                // 自动链接 SDL2 音频库

static constexpr int AUDIO_OUT_SAMPLE_RATE = 44100;             // 本地文件统一输出采样率 (44.1kHz)
static constexpr int AUDIO_OUT_CHANNELS = 2;                    // 统一输出声道数 (双声道立体声)
static constexpr int AUDIO_BYTES_PER_SEC = AUDIO_OUT_SAMPLE_RATE * AUDIO_OUT_CHANNELS * 2; // 每秒字节数 (176400 B/s)
static constexpr size_t AUDIO_PCM_LOW_WATERMARK = AUDIO_BYTES_PER_SEC * 15 / 100; // 保持 150ms 声卡浅水位，兼顾抗抖动与实时推流节拍

struct AudioProcessor::AudioProcessorPrivate {                  // PIMPL 私有结构体：收纳所有解封装、双队列与多线程状态
    QString filePath;                                           // 当前播放文件路径
    std::atomic<double> durationSec{ 0.0 };                     // 媒体总时长 (秒)

    AVFormatContext* fmtCtx = nullptr;                          // 解封装上下文
    int audioStreamIdx = -1;                                    // 音频流索引
    AVCodecContext* codecCtx = nullptr;                         // 音频解码器上下文
    SwrContext* swrCtx = nullptr;                               // 音频重采样上下文
    double audioTimeBase = 0.0;                                 // 音频流时间基准

    PacketQueue packetQueue;                                    // 一级缓冲：压缩包队列
    FrameQueue<AudioFrame> frameQueue{ 16 };                    // 【模板复用】二级缓冲：解码 PCM 帧队列 (最多缓存 16 帧)

    SDL_AudioDeviceID audioDevice = 0;                          // SDL 声卡句柄
    std::vector<uint8_t> pcmBuffer;                             // 喂给 SDL 声卡的紧凑 PCM 缓冲队列
    std::mutex pcmMutex;                                        // 保护 pcmBuffer 的互斥锁
    int activeBytesPerSec = AUDIO_BYTES_PER_SEC;                // 当前打开声卡的每秒字节率 (兼容外部流不同采样率)
    double audioWritePts = 0.0;                                 // pcmBuffer 尾部结束时间戳
    std::atomic<double> audioClock{ 0.0 };                      // 当前真实硬件音频播放时钟 (秒)

    std::thread demuxThread;                                    // 线程 1：解封装线程
    std::thread decodeThread;                                   // 线程 2：解码重采样线程
    std::thread outputThread;                                   // 线程 3：声卡喂流与进度分发线程

    std::atomic<bool> stopFlag{ false };                        // 停止标志位
    std::atomic<bool> seekReq{ false };                         // Seek 请求标志位
    std::atomic<double> seekTargetSec{ 0.0 };                   // Seek 目标时间 (秒)

    std::atomic<int> seekSerial{ 0 };                           // Seek 触发的新序列号
    std::atomic<double> preciseSeekTarget{ 0.0 };               // 精确 Seek 过滤时间点

    std::mutex pauseMutex;                                      // 暂停控制互斥锁
    std::condition_variable pauseCond;                          // 暂停阻塞条件变量
    bool isPaused = false;                                      // 当前是否处于暂停状态
};

AudioProcessor::AudioProcessor(QObject* parent)
    : QObject(parent)
    , d(new AudioProcessorPrivate())
{
    qRegisterMetaType<AudioFrame>("AudioFrame");                // 注册元类型以支持跨线程信号槽传递

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {                // 使用 SubSystem 引用计数初始化，安全与 VideoProcessor 共存
        qDebug() << "AudioProcessor: SDL 音频初始化失败:" << SDL_GetError();
    }
}

AudioProcessor::~AudioProcessor() {
    stop();                                                     // 确保全线程安全退出并清理资源
    SDL_QuitSubSystem(SDL_INIT_AUDIO);                          // 对应退出音频子系统
    delete d;
    d = nullptr;
}

void AudioProcessor::playFile(const QString& filePath) {
    stop();                                                     // 先停止当前播放任务

    d->filePath = filePath;
    d->durationSec = 0.0;
    d->stopFlag = false;
    d->seekReq = false;
    d->audioWritePts = 0.0;
    d->audioClock = 0.0;
    d->seekSerial = 0;
    d->activeBytesPerSec = AUDIO_BYTES_PER_SEC;

    {
        std::lock_guard<std::mutex> lock(d->pauseMutex);
        d->isPaused = false;
    }

    d->demuxThread = std::thread(&AudioProcessor::demuxLoop, this); // 启动解封装总控线程
}

void AudioProcessor::stop() {
    d->stopFlag = true;                                         // 置位全局停止标志

    {
        std::lock_guard<std::mutex> lock(d->pauseMutex);
        d->isPaused = false;                                    // 强行解除暂停防卡死
    }
    d->pauseCond.notify_all();

    d->packetQueue.abort();                                     // 中止全部队列并唤醒线程
    d->frameQueue.abort();

    if (d->demuxThread.joinable()) {
        d->demuxThread.join();                                  // 等待 demuxLoop 回收子线程与 FFmpeg 上下文
    }

    if (d->audioDevice > 0) {                                   // 兜底关闭外部流模式 (startExternalAudio) 打开的声卡
        SDL_PauseAudioDevice(d->audioDevice, 1);
        SDL_CloseAudioDevice(d->audioDevice);
        d->audioDevice = 0;
    }
}

void AudioProcessor::seek(double targetSec) {
    if (targetSec < 0.0) targetSec = 0.0;
    d->seekTargetSec = targetSec;
    d->seekReq = true;                                          // 发起异步 Seek 请求，由 demuxLoop 安全执行
}

void AudioProcessor::setPaused(bool paused) {
    {
        std::lock_guard<std::mutex> lock(d->pauseMutex);
        d->isPaused = paused;
    }
    d->pauseCond.notify_all();

    if (d->audioDevice > 0) {
        SDL_PauseAudioDevice(d->audioDevice, paused ? 1 : 0);   // 同步暂停或恢复声卡硬件输出
    }
}

double AudioProcessor::getDuration() const {
    return d->durationSec.load();
}

void AudioProcessor::startExternalAudio(int sampleRate, int channels) {
    stop();                                                     // 关闭之前可能开启的本地播放线程

    d->stopFlag = false;
    d->seekReq = false;
    d->activeBytesPerSec = sampleRate * channels * static_cast<int>(sizeof(int16_t));

    SDL_AudioSpec wantedSpec;
    SDL_zero(wantedSpec);
    wantedSpec.freq = sampleRate;
    wantedSpec.format = AUDIO_S16SYS;
    wantedSpec.channels = static_cast<Uint8>(channels);
    wantedSpec.samples = 1024;
    wantedSpec.callback = reinterpret_cast<SDL_AudioCallback>(sdlAudioCallback);
    wantedSpec.userdata = this;

    d->audioDevice = SDL_OpenAudioDevice(nullptr, 0, &wantedSpec, nullptr, 0);
    if (d->audioDevice > 0) {
        std::lock_guard<std::mutex> lock(d->pcmMutex);
        d->pcmBuffer.clear();
        d->audioWritePts = 0.0;
        d->audioClock = 0.0;
        SDL_PauseAudioDevice(d->audioDevice, 0);                // 激活声卡准备接收外部推流
    }
}

void AudioProcessor::pushPcmData(const uint8_t* data, int len) {
    if (!data || len <= 0) return;

    while (!d->stopFlag && !d->seekReq) {                       // 限流写入缓冲，防止外部推流过快撑爆内存
        {
            std::lock_guard<std::mutex> lock(d->pcmMutex);
            if (d->pcmBuffer.size() < static_cast<size_t>(d->activeBytesPerSec)) { // 最多缓存约 1 秒音频
                d->pcmBuffer.insert(d->pcmBuffer.end(), data, data + len);
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

void AudioProcessor::pushAudioFrame(const AudioFrame& frame) {
    if (!frame.pcmData.empty()) {
        pushPcmData(frame.pcmData.data(), static_cast<int>(frame.pcmData.size()));
    }
}

void AudioProcessor::sdlAudioCallback(void* userdata, unsigned char* stream, int len) {
    AudioProcessor* self = static_cast<AudioProcessor*>(userdata);
    self->fillAudioStream(stream, len);
}

void AudioProcessor::fillAudioStream(unsigned char* stream, int len) {
    SDL_memset(stream, 0, len);                                 // 先置静音，防止缓冲暂无数据时产生爆音

    std::lock_guard<std::mutex> lock(d->pcmMutex);
    if (d->pcmBuffer.empty()) {
        return;
    }

    int copyLen = (int)d->pcmBuffer.size() > len ? len : (int)d->pcmBuffer.size();
    SDL_memcpy(stream, d->pcmBuffer.data(), copyLen);
    d->pcmBuffer.erase(d->pcmBuffer.begin(), d->pcmBuffer.begin() + copyLen);

    if (d->activeBytesPerSec > 0) {                             // 计算声卡此刻真正播放出的音频时间戳
        double bufferedSec = static_cast<double>(d->pcmBuffer.size()) / d->activeBytesPerSec;
        double curPts = d->audioWritePts - bufferedSec;
        d->audioClock = (curPts > 0.0) ? curPts : 0.0;
    }
}

// =========================================================================
// 线程 1：解封装线程 (打开音频文件 -> 提取时长 -> 读取压缩包送入 PacketQueue)
// =========================================================================
void AudioProcessor::demuxLoop() {
    if (avformat_open_input(&d->fmtCtx, d->filePath.toUtf8().constData(), nullptr, nullptr) != 0) {
        qDebug() << "AudioProcessor: 无法打开文件:" << d->filePath;
        return;
    }

    if (avformat_find_stream_info(d->fmtCtx, nullptr) < 0) {
        avformat_close_input(&d->fmtCtx);
        return;
    }

    d->audioStreamIdx = av_find_best_stream(d->fmtCtx, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0); // 自动查找最佳音频流 (跳过封面图片流)
    if (d->audioStreamIdx < 0) {
        qDebug() << "AudioProcessor: 未找到音频流";
        avformat_close_input(&d->fmtCtx);
        return;
    }

    AVStream* audioStream = d->fmtCtx->streams[d->audioStreamIdx];
    d->audioTimeBase = av_q2d(audioStream->time_base);

    double totalSec = 0.0;                                      // 提取并广播总时长
    if (d->fmtCtx->duration != AV_NOPTS_VALUE) {
        totalSec = d->fmtCtx->duration / static_cast<double>(AV_TIME_BASE);
    }
    else if (audioStream->duration != AV_NOPTS_VALUE) {
        totalSec = audioStream->duration * d->audioTimeBase;
    }
    d->durationSec = totalSec;
    emit sigDurationChanged(totalSec);

    const AVCodec* codec = avcodec_find_decoder(audioStream->codecpar->codec_id);
    if (codec) {
        d->codecCtx = avcodec_alloc_context3(codec);
        avcodec_parameters_to_context(d->codecCtx, audioStream->codecpar);
        if (avcodec_open2(d->codecCtx, codec, nullptr) < 0) {
            avcodec_free_context(&d->codecCtx);
        }
    }
    if (!d->codecCtx) {
        avformat_close_input(&d->fmtCtx);
        return;
    }

    AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;       // 配置重采样器 (统一转为 44100Hz 立体声 S16)
    swr_alloc_set_opts2(
        &d->swrCtx,
        &outLayout, AV_SAMPLE_FMT_S16, AUDIO_OUT_SAMPLE_RATE,
        &d->codecCtx->ch_layout, d->codecCtx->sample_fmt, d->codecCtx->sample_rate,
        0, nullptr
    );
    swr_init(d->swrCtx);

    SDL_AudioSpec wantedSpec;                                   // 打开 SDL 声卡设备
    SDL_zero(wantedSpec);
    wantedSpec.freq = AUDIO_OUT_SAMPLE_RATE;
    wantedSpec.format = AUDIO_S16SYS;
    wantedSpec.channels = AUDIO_OUT_CHANNELS;
    wantedSpec.samples = 1024;
    wantedSpec.callback = reinterpret_cast<SDL_AudioCallback>(sdlAudioCallback);
    wantedSpec.userdata = this;

    d->audioDevice = SDL_OpenAudioDevice(nullptr, 0, &wantedSpec, nullptr, 0);
    if (d->audioDevice == 0) {
        qDebug() << "AudioProcessor: 打开声卡失败:" << SDL_GetError();
        swr_free(&d->swrCtx);
        avcodec_free_context(&d->codecCtx);
        avformat_close_input(&d->fmtCtx);
        return;
    }

    d->packetQueue.start();
    d->frameQueue.start();
    {
        std::lock_guard<std::mutex> lock(d->pcmMutex);
        d->pcmBuffer.clear();
    }
    SDL_PauseAudioDevice(d->audioDevice, 0);                    // 激活声卡输出

    d->decodeThread = std::thread(&AudioProcessor::decodeLoop, this);
    d->outputThread = std::thread(&AudioProcessor::outputLoop, this);

    AVPacket* pkt = av_packet_alloc();
    bool isEof = false;

    while (!d->stopFlag) {
        if (d->seekReq) {                                       // 1. 处理 Seek 跳转请求
            double targetSec = d->seekTargetSec.load();
            int64_t targetTimestamp = static_cast<int64_t>(targetSec / d->audioTimeBase);

            if (av_seek_frame(d->fmtCtx, d->audioStreamIdx, targetTimestamp, AVSEEK_FLAG_BACKWARD) >= 0) {
                d->preciseSeekTarget = targetSec;
                d->seekSerial = d->packetQueue.flush();         // 清空包队列并递增序列号
                d->frameQueue.flush();                          // 清空解码帧队列

                {
                    std::lock_guard<std::mutex> lock(d->pcmMutex);
                    d->pcmBuffer.clear();                       // 清空声卡待播队列，立刻断掉旧声音
                    d->audioWritePts = targetSec;
                    d->audioClock = targetSec;
                }
                d->pauseCond.notify_all();
                isEof = false;
            }
            d->seekReq = false;
        }

        if (isEof) {                                            // 2. 读到末尾后休眠等待回拉 Seek 或停止
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        if (d->packetQueue.size() >= 100) {                     // 3. 限制压缩包缓冲上限
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        int ret = av_read_frame(d->fmtCtx, pkt);                // 4. 读取音频包并分发
        if (ret < 0) {
            if (ret == AVERROR_EOF) {
                d->packetQueue.push(nullptr);                   // 推送 EOF 哨兵通知解码器排空残余音频
                isEof = true;
            }
            continue;
        }

        if (pkt->stream_index == d->audioStreamIdx) {
            d->packetQueue.push(pkt);
        }
        av_packet_unref(pkt);
    }

    av_packet_free(&pkt);

    // 5. 安全中止并回收全部子线程与资源
    d->packetQueue.abort();
    d->frameQueue.abort();
    d->pauseCond.notify_all();

    if (d->decodeThread.joinable()) d->decodeThread.join();
    if (d->outputThread.joinable()) d->outputThread.join();

    if (d->audioDevice > 0) {
        SDL_PauseAudioDevice(d->audioDevice, 1);
        SDL_CloseAudioDevice(d->audioDevice);
        d->audioDevice = 0;
    }

    d->packetQueue.flush();
    d->frameQueue.flush();

    if (d->swrCtx) swr_free(&d->swrCtx);
    if (d->codecCtx) avcodec_free_context(&d->codecCtx);
    if (d->fmtCtx) avformat_close_input(&d->fmtCtx);
}

// =========================================================================
// 线程 2：音频解码线程 (PacketQueue -> 解码重采样 -> FrameQueue<AudioFrame>)
// =========================================================================
void AudioProcessor::decodeLoop() {
    AVFrame* frame = av_frame_alloc();
    if (!frame) return;

    int maxOutSamples = 4096;
    int outBufferSize = av_samples_get_buffer_size(nullptr, AUDIO_OUT_CHANNELS, maxOutSamples, AV_SAMPLE_FMT_S16, 1);
    uint8_t* outBuffer = static_cast<uint8_t*>(av_malloc(outBufferSize));

    int lastSerial = -1;
    bool isSeeking = false;
    double seekTarget = 0.0;
    double fallbackPts = 0.0;

    while (!d->stopFlag) {
        AVPacket* pkt = nullptr;
        int pktSerial = 0;
        if (!d->packetQueue.pop(pkt, pktSerial, true)) break;

        if (pktSerial != lastSerial) {                          // 检测到序列号变化 (Seek 发生)：在本线程安全冲刷解码器
            avcodec_flush_buffers(d->codecCtx);
            lastSerial = pktSerial;
            if (pktSerial == d->seekSerial.load()) {
                isSeeking = true;
                seekTarget = d->preciseSeekTarget.load();
                fallbackPts = seekTarget;
            }
            else {
                isSeeking = false;
            }
        }

        int sendRet = avcodec_send_packet(d->codecCtx, pkt);
        bool isEofPacket = (pkt == nullptr);
        if (pkt) av_packet_free(&pkt);

        if (sendRet < 0 && sendRet != AVERROR(EAGAIN) && sendRet != AVERROR_EOF) continue;

        while (!d->stopFlag) {
            int recvRet = avcodec_receive_frame(d->codecCtx, frame);
            if (recvRet == AVERROR(EAGAIN) || recvRet == AVERROR_EOF) break;
            if (recvRet < 0) break;
            if (pktSerial != d->packetQueue.serial()) break;

            double pts = (frame->pts != AV_NOPTS_VALUE) ? (frame->pts * d->audioTimeBase) : fallbackPts;

            if (isSeeking) {                                    // 精准 Seek 过滤，丢弃关键帧到目标时间点之间的多余采样
                if (pts + 0.02 < seekTarget) continue;
                isSeeking = false;
            }

            int realOutSamples = swr_convert(d->swrCtx, &outBuffer, maxOutSamples,
                (const uint8_t**)frame->data, frame->nb_samples);
            if (realOutSamples > 0) {
                int pcmSize = realOutSamples * AUDIO_OUT_CHANNELS * sizeof(int16_t);
                fallbackPts = pts + static_cast<double>(pcmSize) / AUDIO_BYTES_PER_SEC;

                AudioFrame aFrame;
                aFrame.pcmData.assign(outBuffer, outBuffer + pcmSize);
                aFrame.sampleRate = AUDIO_OUT_SAMPLE_RATE;
                aFrame.channels = AUDIO_OUT_CHANNELS;
                aFrame.pts = pts;

                d->frameQueue.push(std::move(aFrame), pktSerial, false); // 推入 FrameQueue<AudioFrame> 限流等待输出
            }
        }

        if (isEofPacket && pktSerial == d->packetQueue.serial()) {
            AudioFrame eofDummy;
            d->frameQueue.push(std::move(eofDummy), pktSerial, true); // 推送结束哨兵帧通知输出线程
        }
    }

    av_free(outBuffer);
    av_frame_free(&frame);
}

// =========================================================================
// 线程 3：音频输出调度线程 (FrameQueue<AudioFrame> -> 广播信号与进度 -> 喂入 SDL 浅缓冲)
// =========================================================================
void AudioProcessor::outputLoop() {
    double lastEmitPosSec = -1.0;                               // 记录上次通知界面的时间戳，节流避免过于频繁刷 UI

    while (!d->stopFlag) {
        {
            std::unique_lock<std::mutex> lock(d->pauseMutex);   // 若处于暂停状态则原地挂起
            d->pauseCond.wait(lock, [&] {
                return !d->isPaused || d->stopFlag;
                });
        }
        if (d->stopFlag) break;

        FrameNode<AudioFrame> node;                             // 【模板复用】使用通用 FrameNode<AudioFrame>
        if (!d->frameQueue.pop(node, true)) break;

        if (node.serial != d->packetQueue.serial()) continue;   // 丢弃 Seek 过期旧帧

        if (node.isEof) {                                       // 收到末尾哨兵帧：等声卡把最后一点尾音播完再发结束信号
            while (!d->stopFlag && node.serial == d->packetQueue.serial()) {
                {
                    std::lock_guard<std::mutex> lock(d->pcmMutex);
                    if (d->pcmBuffer.empty()) break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            if (!d->stopFlag && node.serial == d->packetQueue.serial()) {
                emit sigPositionChanged(d->durationSec.load());
                emit sigAudioFinished();
            }
            continue;
        }

        int pcmSize = static_cast<int>(node.frame.pcmData.size());
        bool pushed = false;

        // 匀速写入 SDL 浅水位缓冲 (150ms)，确保向外发射的 frameReady 严格贴合真实播放时间线
        while (!d->stopFlag && node.serial == d->packetQueue.serial()) {
            {
                std::unique_lock<std::mutex> pLock(d->pauseMutex);
                if (d->isPaused) {
                    d->pauseCond.wait(pLock, [&] {
                        return !d->isPaused || d->stopFlag || node.serial != d->packetQueue.serial();
                        });
                }
            }
            if (d->stopFlag || node.serial != d->packetQueue.serial()) break;

            {
                std::lock_guard<std::mutex> lock(d->pcmMutex);
                if (node.serial != d->packetQueue.serial()) break; // 锁内二次校验序列号，严防 Seek 残音混入

                if (d->pcmBuffer.size() < AUDIO_PCM_LOW_WATERMARK) {
                    d->pcmBuffer.insert(d->pcmBuffer.end(), node.frame.pcmData.begin(), node.frame.pcmData.end());
                    d->audioWritePts = node.frame.pts + static_cast<double>(pcmSize) / AUDIO_BYTES_PER_SEC;
                    pushed = true;
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }

        if (pushed) {
            emit frameReady(node.frame);                        // 按真实播放节拍抛出音频帧 (供 NDI 推流或频谱绘制)

            double curClock = d->audioClock.load();             // 节流发送进度变化信号 (每约 100ms 刷新一次 UI)
            if (lastEmitPosSec < 0.0 || curClock - lastEmitPosSec >= 0.1 || curClock < lastEmitPosSec) {
                lastEmitPosSec = curClock;
                emit sigPositionChanged(curClock);
            }
        }
    }
}