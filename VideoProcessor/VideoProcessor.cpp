#include "VideoProcessor.h"
#include "PacketQueue.h"                                        // 引入压缩包队列
#include "FrameQueue.h"                                         // 引入通用帧队列模板
#include <QDebug>                                               // Qt 调试日志
#include <thread>                                               // C++11 标准线程
#include <atomic>                                               // 原子操作变量
#include <mutex>                                                // 互斥锁
#include <condition_variable>                                   // 条件变量
#include <chrono>                                               // 高精度系统时钟

#define SDL_MAIN_HANDLED                                        // 防止 SDL 劫持 main 入口
#include <SDL.h>                                                // SDL2 音频输出头文件

extern "C" {
#include <libavformat/avformat.h>                               // FFmpeg 解封装
#include <libavcodec/avcodec.h>                                 // FFmpeg 编解码
#include <libswscale/swscale.h>                                 // FFmpeg 图像格式转换
#include <libswresample/swresample.h>                           // FFmpeg 音频重采样
#include <libavutil/opt.h>                                      // 参数工具
#include <libavutil/channel_layout.h>                           // 声道布局
}

#pragma comment(lib, "avformat.lib")                            // 自动链接 FFmpeg 解封装库
#pragma comment(lib, "avcodec.lib")                             // 自动链接 FFmpeg 编解码库
#pragma comment(lib, "avutil.lib")                              // 自动链接 FFmpeg 工具库
#pragma comment(lib, "swscale.lib")                             // 自动链接 FFmpeg 图像转换库
#pragma comment(lib, "swresample.lib")                          // 自动链接 FFmpeg 音频重采样库
#pragma comment(lib, "SDL2.lib")                                // 自动链接 SDL2 音频库

static constexpr int AUDIO_OUT_SAMPLE_RATE = 44100;             // 统一输出采样率 (44.1kHz)
static constexpr int AUDIO_OUT_CHANNELS = 2;                    // 统一输出声道数 (双声道立体声)
static constexpr int AUDIO_BYTES_PER_SEC = AUDIO_OUT_SAMPLE_RATE * AUDIO_OUT_CHANNELS * 2; // 每秒字节数 (176400 B/s)
static constexpr size_t AUDIO_PCM_LOW_WATERMARK = AUDIO_BYTES_PER_SEC * 15 / 100; // 【核心】仅保留 150ms 声卡浅缓存，确保推流与画面严密对齐！

struct VideoProcessor::VideoProcessorPrivate {                  // PIMPL 私有结构体
    QString filePath;                                           // 当前播放路径
    std::atomic<double> durationSec{ 0.0 };                     // 媒体总时长 (秒)

    AVFormatContext* fmtCtx = nullptr;                          // 解封装上下文
    int videoStreamIdx = -1;                                    // 视频流索引
    int audioStreamIdx = -1;                                    // 音频流索引 (-1 表示无伴音)

    AVCodecContext* videoCodecCtx = nullptr;                    // 视频解码器上下文
    AVCodecContext* audioCodecCtx = nullptr;                    // 音频解码器上下文
    SwsContext* swsCtx = nullptr;                               // 视频 YUV->RGBA 转换上下文
    SwrContext* swrCtx = nullptr;                               // 音频重采样上下文

    int swsSrcW = 0, swsSrcH = 0, swsSrcFmt = -1;               // 上次转换参数 (支持动态分辨率切换)

    double videoTimeBase = 0.0;                                 // 视频流时间基准
    double audioTimeBase = 0.0;                                 // 音频流时间基准
    double defaultFrameDuration = 0.04;                         // 视频默认单帧间隔 (秒)

    PacketQueue videoPacketQueue;                               // 视频压缩包队列
    PacketQueue audioPacketQueue;                               // 音频压缩包队列
    FrameQueue<VideoFrame>      videoFrameQueue{ 5 };           // 视频解码帧队列 (最多 5 帧 RGBA)
    FrameQueue<VideoAudioFrame> audioFrameQueue{ 16 };          // 【新增】音频解码帧队列 (最多 16 帧 PCM)

    SDL_AudioDeviceID audioDevice = 0;                          // SDL 声卡句柄
    std::vector<uint8_t> pcmBuffer;                             // SDL 浅水位待播 PCM 缓冲
    std::mutex pcmMutex;                                        // 保护 pcmBuffer 的互斥锁
    double audioWritePts = 0.0;                                 // pcmBuffer 尾部结束时间戳
    std::atomic<double> audioClock{ 0.0 };                      // 实时硬件音频主时钟 (秒)
    std::atomic<bool> hasAudio{ false };                        // 是否有伴音
    std::atomic<bool> audioFinished{ false };                   // 音频流是否已先于视频播放完毕

    std::thread demuxThread;                                    // 线程 1：解封装线程
    std::thread audioDecodeThread;                              // 线程 2：音频解码线程
    std::thread audioOutputThread;                              // 线程 3：【新增】音频输出调度线程
    std::thread videoDecodeThread;                              // 线程 4：视频解码线程
    std::thread videoRenderThread;                              // 线程 5：视频同步渲染线程

    std::atomic<bool> stopFlag{ false };                        // 全局停止标志
    std::atomic<bool> seekReq{ false };                         // Seek 请求标志
    std::atomic<double> seekTargetSec{ 0.0 };                   // Seek 目标时间 (秒)

    std::atomic<int> videoSeekSerial{ 0 };                      // 视频 Seek 序列号
    std::atomic<int> audioSeekSerial{ 0 };                      // 音频 Seek 序列号
    std::atomic<double> preciseSeekTarget{ 0.0 };               // 精确 Seek 过滤目标时间点

    std::mutex pauseMutex;                                      // 暂停控制互斥锁
    std::condition_variable pauseCond;                          // 暂停条件变量
    bool isPaused = false;                                      // 是否处于暂停状态
    std::atomic<bool> needResetWallClock{ true };               // 无音频墙上时钟锚点重置标志
    std::atomic<bool> stepPreviewFrame{ false };                // 暂停时拖动 Seek 刷新单帧预览标志
};

VideoProcessor::VideoProcessor(QObject* parent)
    : QObject(parent)
    , d(new VideoProcessorPrivate())
{
    qRegisterMetaType<VideoFrame>("VideoFrame");                // 注册视频帧元类型支持跨线程信号槽
    qRegisterMetaType<VideoAudioFrame>("VideoAudioFrame");      // 注册音频帧元类型支持跨线程信号槽

    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {                // SubSystem 引用计数方式初始化 SDL 音频
        qDebug() << "VideoProcessor: SDL 音频初始化失败:" << SDL_GetError();
    }
}

VideoProcessor::~VideoProcessor() {
    stop();
    SDL_QuitSubSystem(SDL_INIT_AUDIO);                          // 对应退出音频子系统
    delete d;
    d = nullptr;
}

void VideoProcessor::playFile(const QString& filePath) {
    stop();

    d->filePath = filePath;
    d->durationSec = 0.0;
    d->stopFlag = false;
    d->seekReq = false;
    d->audioClock = 0.0;
    d->audioWritePts = 0.0;
    d->hasAudio = false;
    d->audioFinished = false;
    d->videoSeekSerial = 0;
    d->audioSeekSerial = 0;
    d->needResetWallClock = true;
    d->stepPreviewFrame = false;

    {
        std::lock_guard<std::mutex> lock(d->pauseMutex);
        d->isPaused = false;
    }

    d->demuxThread = std::thread(&VideoProcessor::demuxLoop, this);
}

void VideoProcessor::stop() {
    d->stopFlag = true;

    {
        std::lock_guard<std::mutex> lock(d->pauseMutex);
        d->isPaused = false;
    }
    d->pauseCond.notify_all();

    d->videoPacketQueue.abort();                                // 中止全部 4 个队列
    d->audioPacketQueue.abort();
    d->videoFrameQueue.abort();
    d->audioFrameQueue.abort();

    if (d->demuxThread.joinable()) {
        d->demuxThread.join();
    }
}

void VideoProcessor::seek(double targetSec) {
    if (targetSec < 0.0) targetSec = 0.0;
    d->seekTargetSec = targetSec;
    d->seekReq = true;
}

void VideoProcessor::setPaused(bool paused) {
    {
        std::lock_guard<std::mutex> lock(d->pauseMutex);
        if (d->isPaused && !paused) {
            d->needResetWallClock = true;
        }
        d->isPaused = paused;
    }
    d->pauseCond.notify_all();                                  // 同时唤醒视频渲染线程与音频输出线程

    if (d->audioDevice > 0) {
        SDL_PauseAudioDevice(d->audioDevice, paused ? 1 : 0);   // 同步暂停/恢复声卡硬件
    }
}

double VideoProcessor::getDuration() const {
    return d->durationSec.load();
}

void VideoProcessor::pushRgbaData(const uint8_t* data, int size, int width, int height, double pts) {
    if (!data || size <= 0 || width <= 0 || height <= 0) return;

    VideoFrame vFrame;
    vFrame.width = width;
    vFrame.height = height;
    vFrame.pts = pts;
    vFrame.rgbaData.assign(data, data + size);

    emit frameReady(vFrame);
}

void VideoProcessor::sdlAudioCallback(void* userdata, unsigned char* stream, int len) {
    VideoProcessor* self = static_cast<VideoProcessor*>(userdata);
    self->fillAudioStream(stream, len);
}

void VideoProcessor::fillAudioStream(unsigned char* stream, int len) {
    SDL_memset(stream, 0, len);

    std::lock_guard<std::mutex> lock(d->pcmMutex);
    if (d->pcmBuffer.empty()) {
        return;
    }

    int copyLen = (int)d->pcmBuffer.size() > len ? len : (int)d->pcmBuffer.size();
    SDL_memcpy(stream, d->pcmBuffer.data(), copyLen);
    d->pcmBuffer.erase(d->pcmBuffer.begin(), d->pcmBuffer.begin() + copyLen);

    double bufferedSec = static_cast<double>(d->pcmBuffer.size()) / AUDIO_BYTES_PER_SEC;
    double curPts = d->audioWritePts - bufferedSec;
    d->audioClock = (curPts > 0.0) ? curPts : 0.0;
}

// =========================================================================
// 线程 1：解封装总控线程
// =========================================================================
void VideoProcessor::demuxLoop() {
    if (avformat_open_input(&d->fmtCtx, d->filePath.toUtf8().constData(), nullptr, nullptr) != 0) {
        qDebug() << "VideoProcessor: 无法打开视频文件:" << d->filePath;
        return;
    }

    if (avformat_find_stream_info(d->fmtCtx, nullptr) < 0) {
        avformat_close_input(&d->fmtCtx);
        return;
    }

    d->videoStreamIdx = av_find_best_stream(d->fmtCtx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    d->audioStreamIdx = av_find_best_stream(d->fmtCtx, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);

    if (d->videoStreamIdx < 0) {
        qDebug() << "VideoProcessor: 文件中不包含视频流";
        avformat_close_input(&d->fmtCtx);
        return;
    }

    AVStream* videoStream = d->fmtCtx->streams[d->videoStreamIdx];
    d->videoTimeBase = av_q2d(videoStream->time_base);

    double totalSec = 0.0;
    if (d->fmtCtx->duration != AV_NOPTS_VALUE) {
        totalSec = d->fmtCtx->duration / static_cast<double>(AV_TIME_BASE);
    }
    else if (videoStream->duration != AV_NOPTS_VALUE) {
        totalSec = videoStream->duration * d->videoTimeBase;
    }
    d->durationSec = totalSec;
    emit sigDurationChanged(totalSec);

    AVRational frameRate = av_guess_frame_rate(d->fmtCtx, videoStream, nullptr);
    double fps = (frameRate.num && frameRate.den) ? av_q2d(frameRate) : 25.0;
    d->defaultFrameDuration = 1.0 / ((fps > 0.0 && fps < 240.0) ? fps : 25.0);

    // 1. 初始化视频解码器
    const AVCodec* vCodec = avcodec_find_decoder(videoStream->codecpar->codec_id);
    if (vCodec) {
        d->videoCodecCtx = avcodec_alloc_context3(vCodec);
        avcodec_parameters_to_context(d->videoCodecCtx, videoStream->codecpar);
        d->videoCodecCtx->thread_count = 0;
        if (avcodec_open2(d->videoCodecCtx, vCodec, nullptr) < 0) {
            avcodec_free_context(&d->videoCodecCtx);
        }
    }
    if (!d->videoCodecCtx) {
        avformat_close_input(&d->fmtCtx);
        return;
    }

    // 2. 初始化音频解码器、重采样与 SDL 声卡
    if (d->audioStreamIdx >= 0) {
        AVStream* audioStream = d->fmtCtx->streams[d->audioStreamIdx];
        d->audioTimeBase = av_q2d(audioStream->time_base);

        const AVCodec* aCodec = avcodec_find_decoder(audioStream->codecpar->codec_id);
        if (aCodec) {
            d->audioCodecCtx = avcodec_alloc_context3(aCodec);
            avcodec_parameters_to_context(d->audioCodecCtx, audioStream->codecpar);
            if (avcodec_open2(d->audioCodecCtx, aCodec, nullptr) == 0) {
                AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;
                swr_alloc_set_opts2(
                    &d->swrCtx,
                    &outLayout, AV_SAMPLE_FMT_S16, AUDIO_OUT_SAMPLE_RATE,
                    &d->audioCodecCtx->ch_layout, d->audioCodecCtx->sample_fmt, d->audioCodecCtx->sample_rate,
                    0, nullptr
                );
                swr_init(d->swrCtx);

                SDL_AudioSpec wantedSpec;
                SDL_zero(wantedSpec);
                wantedSpec.freq = AUDIO_OUT_SAMPLE_RATE;
                wantedSpec.format = AUDIO_S16SYS;
                wantedSpec.channels = AUDIO_OUT_CHANNELS;
                wantedSpec.samples = 1024;
                wantedSpec.callback = reinterpret_cast<SDL_AudioCallback>(sdlAudioCallback);
                wantedSpec.userdata = this;

                d->audioDevice = SDL_OpenAudioDevice(nullptr, 0, &wantedSpec, nullptr, 0);
                if (d->audioDevice > 0) {
                    d->hasAudio = true;
                    SDL_PauseAudioDevice(d->audioDevice, 0);
                }
            }
        }
        if (!d->hasAudio) {
            if (d->swrCtx) swr_free(&d->swrCtx);
            if (d->audioCodecCtx) avcodec_free_context(&d->audioCodecCtx);
            d->audioStreamIdx = -1;
        }
    }

    // 3. 启动所有队列与 4 个工作子线程
    d->videoPacketQueue.start();
    d->audioPacketQueue.start();
    d->videoFrameQueue.start();
    d->audioFrameQueue.start();
    {
        std::lock_guard<std::mutex> lock(d->pcmMutex);
        d->pcmBuffer.clear();
    }

    d->videoDecodeThread = std::thread(&VideoProcessor::videoDecodeLoop, this);
    d->videoRenderThread = std::thread(&VideoProcessor::videoRenderLoop, this);
    if (d->hasAudio) {
        d->audioDecodeThread = std::thread(&VideoProcessor::audioDecodeLoop, this);
        d->audioOutputThread = std::thread(&VideoProcessor::audioOutputLoop, this); // 启动音频输出调度线程
    }

    // 4. 读包主循环
    AVPacket* pkt = av_packet_alloc();
    bool isEof = false;

    while (!d->stopFlag) {
        if (d->seekReq) {
            double targetSec = d->seekTargetSec.load();
            int64_t seekTargetUs = static_cast<int64_t>(targetSec * AV_TIME_BASE);

            if (av_seek_frame(d->fmtCtx, -1, seekTargetUs, AVSEEK_FLAG_BACKWARD) >= 0) {
                d->preciseSeekTarget = targetSec;
                d->videoSeekSerial = d->videoPacketQueue.flush();
                d->videoFrameQueue.flush();

                if (d->hasAudio) {
                    d->audioSeekSerial = d->audioPacketQueue.flush();
                    d->audioFrameQueue.flush();                 // 清空音频预解码帧队列
                    std::lock_guard<std::mutex> lock(d->pcmMutex);
                    d->pcmBuffer.clear();
                    d->audioWritePts = targetSec;
                    d->audioClock = targetSec;
                    d->audioFinished = false;
                }

                d->needResetWallClock = true;
                d->stepPreviewFrame = true;
                d->pauseCond.notify_all();
                isEof = false;
            }
            d->seekReq = false;
        }

        if (isEof) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        bool videoEnough = d->videoPacketQueue.size() >= 60;
        bool audioEnough = (!d->hasAudio) || (d->audioPacketQueue.size() >= 60);
        if ((videoEnough && audioEnough) || (d->videoPacketQueue.size() + d->audioPacketQueue.size() >= 400)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        int ret = av_read_frame(d->fmtCtx, pkt);
        if (ret < 0) {
            if (ret == AVERROR_EOF) {
                d->videoPacketQueue.push(nullptr);
                if (d->hasAudio) d->audioPacketQueue.push(nullptr);
                isEof = true;
            }
            continue;
        }

        if (pkt->stream_index == d->videoStreamIdx) {
            d->videoPacketQueue.push(pkt);
        }
        else if (d->hasAudio && pkt->stream_index == d->audioStreamIdx) {
            d->audioPacketQueue.push(pkt);
        }

        av_packet_unref(pkt);
    }

    av_packet_free(&pkt);

    // 5. 安全中止并回收全子线程与资源
    d->videoPacketQueue.abort();
    d->audioPacketQueue.abort();
    d->videoFrameQueue.abort();
    d->audioFrameQueue.abort();
    d->pauseCond.notify_all();

    if (d->audioDecodeThread.joinable()) d->audioDecodeThread.join();
    if (d->audioOutputThread.joinable()) d->audioOutputThread.join();
    if (d->videoDecodeThread.joinable()) d->videoDecodeThread.join();
    if (d->videoRenderThread.joinable()) d->videoRenderThread.join();

    if (d->audioDevice > 0) {
        SDL_PauseAudioDevice(d->audioDevice, 1);
        SDL_CloseAudioDevice(d->audioDevice);
        d->audioDevice = 0;
    }

    d->videoPacketQueue.flush();
    d->audioPacketQueue.flush();
    d->videoFrameQueue.flush();
    d->audioFrameQueue.flush();

    if (d->swsCtx) { sws_freeContext(d->swsCtx); d->swsCtx = nullptr; }
    d->swsSrcW = d->swsSrcH = 0; d->swsSrcFmt = -1;
    if (d->swrCtx) swr_free(&d->swrCtx);
    if (d->videoCodecCtx) avcodec_free_context(&d->videoCodecCtx);
    if (d->audioCodecCtx) avcodec_free_context(&d->audioCodecCtx);
    if (d->fmtCtx) avformat_close_input(&d->fmtCtx);
}

// =========================================================================
// 线程 2：音频解码线程 (Audio PacketQueue -> 解码重采样 -> Audio FrameQueue)
// =========================================================================
void VideoProcessor::audioDecodeLoop() {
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
        if (!d->audioPacketQueue.pop(pkt, pktSerial, true)) break;

        if (pktSerial != lastSerial) {                          // 检测到 Seek：在本线程安全冲刷音频解码器
            avcodec_flush_buffers(d->audioCodecCtx);
            lastSerial = pktSerial;
            if (pktSerial == d->audioSeekSerial.load()) {
                isSeeking = true;
                seekTarget = d->preciseSeekTarget.load();
                fallbackPts = seekTarget;
            }
            else {
                isSeeking = false;
            }
        }

        int sendRet = avcodec_send_packet(d->audioCodecCtx, pkt);
        bool isEofPacket = (pkt == nullptr);
        if (pkt) av_packet_free(&pkt);

        if (sendRet < 0 && sendRet != AVERROR(EAGAIN) && sendRet != AVERROR_EOF) continue;

        while (!d->stopFlag) {
            int recvRet = avcodec_receive_frame(d->audioCodecCtx, frame);
            if (recvRet == AVERROR(EAGAIN) || recvRet == AVERROR_EOF) break;
            if (recvRet < 0) break;
            if (pktSerial != d->audioPacketQueue.serial()) break;

            double pts = (frame->pts != AV_NOPTS_VALUE) ? (frame->pts * d->audioTimeBase) : fallbackPts;

            if (isSeeking) {                                    // 精准 Seek 滤除过渡音频帧
                if (pts + 0.02 < seekTarget) continue;
                isSeeking = false;
            }

            int realSamples = swr_convert(d->swrCtx, &outBuffer, maxOutSamples,
                (const uint8_t**)frame->data, frame->nb_samples);
            if (realSamples > 0) {
                int pcmSize = realSamples * AUDIO_OUT_CHANNELS * sizeof(int16_t);
                fallbackPts = pts + static_cast<double>(pcmSize) / AUDIO_BYTES_PER_SEC;

                VideoAudioFrame aFrame;
                aFrame.pcmData.assign(outBuffer, outBuffer + pcmSize);
                aFrame.sampleRate = AUDIO_OUT_SAMPLE_RATE;
                aFrame.channels = AUDIO_OUT_CHANNELS;
                aFrame.pts = pts;

                d->audioFrameQueue.push(std::move(aFrame), pktSerial, false); // 推入 AudioFrameQueue (满时阻塞，不提前冲垮推流节拍)
            }
        }

        if (isEofPacket && pktSerial == d->audioPacketQueue.serial()) {
            VideoAudioFrame eofDummy;
            d->audioFrameQueue.push(std::move(eofDummy), pktSerial, true); // 推送结束哨兵帧给 outputLoop
        }
    }

    av_free(outBuffer);
    av_frame_free(&frame);
}

// =========================================================================
// 线程 3：音频输出调度线程 (Audio FrameQueue -> 浅缓冲喂声卡 + 按节拍发射推流信号)
// =========================================================================
void VideoProcessor::audioOutputLoop() {
    while (!d->stopFlag) {
        {
            std::unique_lock<std::mutex> lock(d->pauseMutex);   // 暂停时原地挂起，立刻停止向外推流音频
            d->pauseCond.wait(lock, [&] {
                return !d->isPaused || d->stopFlag;
                });
        }
        if (d->stopFlag) break;

        FrameNode<VideoAudioFrame> node;
        if (!d->audioFrameQueue.pop(node, true)) break;

        if (node.serial != d->audioPacketQueue.serial()) continue; // 丢弃 Seek 过期旧帧

        if (node.isEof) {                                       // 音频全部解完：等浅缓冲那 150ms 尾音播完后标记结束
            while (!d->stopFlag && node.serial == d->audioPacketQueue.serial()) {
                {
                    std::lock_guard<std::mutex> lock(d->pcmMutex);
                    if (d->pcmBuffer.empty()) break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            if (!d->stopFlag && node.serial == d->audioPacketQueue.serial()) {
                d->audioFinished = true;                        // 告知视频渲染线程切回自控速 (防止音频比视频短时卡死)
            }
            continue;
        }

        int pcmSize = static_cast<int>(node.frame.pcmData.size());
        bool pushed = false;

        // 匀速写入 SDL 浅水位缓冲 (150ms)，确保向外发射的 audioFrameReady 与视频画面几乎处于同一时间线！
        while (!d->stopFlag && node.serial == d->audioPacketQueue.serial()) {
            {
                std::unique_lock<std::mutex> pLock(d->pauseMutex);
                if (d->isPaused) {
                    d->pauseCond.wait(pLock, [&] {
                        return !d->isPaused || d->stopFlag || node.serial != d->audioPacketQueue.serial();
                        });
                }
            }
            if (d->stopFlag || node.serial != d->audioPacketQueue.serial()) break;

            {
                std::lock_guard<std::mutex> lock(d->pcmMutex);
                if (node.serial != d->audioPacketQueue.serial()) break; // 锁内二次校验序列号，严防 Seek 残音混入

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
            emit audioFrameReady(node.frame);                   // 【核心推流接口】按真实播放节拍同步抛出 PCM 帧给 NDI/RTSP/RTMP！
        }
    }
}

// =========================================================================
// 线程 4：视频解码线程 (Video PacketQueue -> 解码转 RGBA -> Video FrameQueue)
// =========================================================================
void VideoProcessor::videoDecodeLoop() {
    AVFrame* frame = av_frame_alloc();
    if (!frame) return;

    int lastSerial = -1;
    bool isSeeking = false;
    double seekTarget = 0.0;

    while (!d->stopFlag) {
        AVPacket* pkt = nullptr;
        int pktSerial = 0;
        if (!d->videoPacketQueue.pop(pkt, pktSerial, true)) break;

        if (pktSerial != lastSerial) {
            avcodec_flush_buffers(d->videoCodecCtx);
            lastSerial = pktSerial;
            if (pktSerial == d->videoSeekSerial.load()) {
                isSeeking = true;
                seekTarget = d->preciseSeekTarget.load();
            }
            else {
                isSeeking = false;
            }
        }

        int sendRet = avcodec_send_packet(d->videoCodecCtx, pkt);
        bool isEofPacket = (pkt == nullptr);
        if (pkt) av_packet_free(&pkt);

        if (sendRet < 0 && sendRet != AVERROR(EAGAIN) && sendRet != AVERROR_EOF) continue;

        while (!d->stopFlag) {
            int recvRet = avcodec_receive_frame(d->videoCodecCtx, frame);
            if (recvRet == AVERROR(EAGAIN) || recvRet == AVERROR_EOF) break;
            if (recvRet < 0) break;
            if (pktSerial != d->videoPacketQueue.serial()) break;

            int64_t rawPts = (frame->best_effort_timestamp != AV_NOPTS_VALUE) ? frame->best_effort_timestamp : frame->pts;
            double pts = (rawPts != AV_NOPTS_VALUE) ? (rawPts * d->videoTimeBase) : 0.0;

            if (isSeeking) {
                if (pts + 0.005 < seekTarget) continue;
                isSeeking = false;
            }

            int w = frame->width;
            int h = frame->height;
            if (w <= 0 || h <= 0) continue;

            if (!d->swsCtx || d->swsSrcW != w || d->swsSrcH != h || d->swsSrcFmt != frame->format) {
                if (d->swsCtx) sws_freeContext(d->swsCtx);
                d->swsCtx = sws_getContext(w, h, (AVPixelFormat)frame->format,
                    w, h, AV_PIX_FMT_RGBA,
                    SWS_BILINEAR, nullptr, nullptr, nullptr);
                d->swsSrcW = w; d->swsSrcH = h; d->swsSrcFmt = frame->format;
            }
            if (!d->swsCtx) continue;

            VideoFrame vFrame;
            vFrame.width = w;
            vFrame.height = h;
            vFrame.pts = pts;
            vFrame.rgbaData.resize(w * h * 4);

            uint8_t* dstData[4] = { vFrame.rgbaData.data(), nullptr, nullptr, nullptr };
            int dstLinesize[4] = { w * 4, 0, 0, 0 };
            sws_scale(d->swsCtx, frame->data, frame->linesize, 0, h, dstData, dstLinesize);

            d->videoFrameQueue.push(std::move(vFrame), pktSerial, false);
        }

        if (isEofPacket && pktSerial == d->videoPacketQueue.serial()) {
            VideoFrame eofDummy;
            d->videoFrameQueue.push(std::move(eofDummy), pktSerial, true);
        }
    }

    av_frame_free(&frame);
}

// =========================================================================
// 线程 5：视频同步渲染线程
// =========================================================================
void VideoProcessor::videoRenderLoop() {
    int lastRenderSerial = -1;
    double basePts = 0.0;
    auto baseWallTime = std::chrono::steady_clock::now();

    while (!d->stopFlag) {
        {
            std::unique_lock<std::mutex> lock(d->pauseMutex);
            d->pauseCond.wait(lock, [&] {
                return !d->isPaused || d->stopFlag || d->stepPreviewFrame;
                });
        }
        if (d->stopFlag) break;

        FrameNode<VideoFrame> node;
        if (!d->videoFrameQueue.pop(node, true)) break;

        if (node.serial != d->videoPacketQueue.serial()) continue;

        if (node.isEof) {
            emit sigVideoFinished();
            continue;
        }

        if (node.serial != lastRenderSerial) {
            lastRenderSerial = node.serial;
            d->needResetWallClock = true;
        }

        bool isPreviewInPause = d->stepPreviewFrame.exchange(false);
        bool useAudioSync = d->hasAudio.load() && !d->audioFinished.load();

        if (!isPreviewInPause) {
            if (useAudioSync) {
                double diff = node.frame.pts - d->audioClock.load();

                if (diff > 1.0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds((int)(d->defaultFrameDuration * 1000)));
                }
                else if (diff > 0.003) {
                    while (!d->stopFlag && !d->isPaused && node.serial == d->videoPacketQueue.serial()) {
                        double remain = node.frame.pts - d->audioClock.load();
                        if (remain <= 0.002) break;
                        int sleepMs = (remain > 0.02) ? 5 : 2;
                        std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
                    }
                }
                else if (diff < -0.05 && diff > -1.0 && !d->videoFrameQueue.empty()) {
                    continue;
                }
            }
            else {
                if (d->needResetWallClock.exchange(false)) {
                    basePts = node.frame.pts;
                    baseWallTime = std::chrono::steady_clock::now();
                }

                double targetElapsed = node.frame.pts - basePts;
                auto now = std::chrono::steady_clock::now();
                double actualElapsed = std::chrono::duration<double>(now - baseWallTime).count();
                double diff = targetElapsed - actualElapsed;

                if (diff > 1.0 || diff < -1.0) {
                    basePts = node.frame.pts;
                    baseWallTime = now;
                }
                else if (diff > 0.002) {
                    while (!d->stopFlag && !d->isPaused && node.serial == d->videoPacketQueue.serial()) {
                        double curActual = std::chrono::duration<double>(std::chrono::steady_clock::now() - baseWallTime).count();
                        if (curActual >= targetElapsed - 0.001) break;
                        double remainMs = (targetElapsed - curActual) * 1000.0;
                        int sleepMs = (remainMs > 10.0) ? 5 : 1;
                        std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
                    }
                }
                else if (diff < -0.10 && !d->videoFrameQueue.empty()) {
                    continue;
                }
            }
        }

        if (!d->stopFlag && node.serial == d->videoPacketQueue.serial()) {
            emit frameReady(node.frame);
        }
    }
}