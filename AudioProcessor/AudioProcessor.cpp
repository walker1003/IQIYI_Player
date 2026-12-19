#include "AudioProcessor.h"
#include <QDebug>
#include <vector>
#include <mutex>

#define SDL_MAIN_HANDLED
#include <SDL.h>

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
}

#pragma comment(lib, "SDL2.lib")
#pragma comment(lib, "swresample.lib")

struct AudioProcessor::AudioDecoderPrivate {
    SDL_AudioDeviceID audioDevice = 0;              // SDL 音频输出设备句柄 ID
    std::vector<uint8_t> pcmBuffer;                 // 待播放 PCM 数据环形/线性缓冲队列
    std::mutex bufferMutex;                         // 互斥锁
};

AudioProcessor::AudioProcessor(QObject* parent) : QThread(parent), d(new AudioDecoderPrivate()) {
    qRegisterMetaType<AudioFrame>("AudioFrame");    // 注册 AudioFrame 元类型，支持跨线程信号槽

    if (SDL_Init(SDL_INIT_AUDIO) < 0) {
        qDebug() << "SDL 初始化失败:" << SDL_GetError();
    }
}

AudioProcessor::~AudioProcessor() {
    stop();
    wait();

    if (d->audioDevice > 0) {
        SDL_CloseAudioDevice(d->audioDevice);
    }
    SDL_Quit();

    delete d;
    d = nullptr;
}

void AudioProcessor::playFile(const QString& filePath) {
    stop();
    wait();

    m_filePath = filePath;
    m_stopFlag = false;
    m_seekReq = false;
    start();
}

void AudioProcessor::stop() {
    m_stopFlag = true;
    if (d && d->audioDevice > 0) {
        SDL_PauseAudioDevice(d->audioDevice, 1);
    }
}

void AudioProcessor::seek(double targetSec) {
    if (targetSec < 0.0) targetSec = 0.0;
    m_seekTargetSec = targetSec;
    m_seekReq = true;
}

void AudioProcessor::pushPcmData(const uint8_t* data, int len) {
    if (!data || len <= 0) return;

    while (!m_stopFlag && !m_seekReq) {
        {
            std::lock_guard<std::mutex> locker(d->bufferMutex);
            if (d->pcmBuffer.size() < 44100 * 4) {                              // 限制最大缓存约 1 秒音频 (44100Hz × 2声道 × 2字节)
                d->pcmBuffer.insert(d->pcmBuffer.end(), data, data + len);      // 深拷贝 PCM 帧追加至队列尾部
                break;
            }
        }
        QThread::msleep(5);                                                     // 队列已满，休眠 5ms 等待声卡消费
    }
}

void AudioProcessor::pushAudioFrame(const AudioFrame& frame) {
    if (!frame.pcmData.empty()) {
        pushPcmData(frame.pcmData.data(), static_cast<int>(frame.pcmData.size()));
    }
}

void AudioProcessor::startExternalAudio(int sampleRate, int channels) {
    stop();
    wait();

    m_stopFlag = false;
    m_seekReq = false;

    SDL_AudioSpec wantedSpec;                                                   // 配置 SDL 声卡硬件参数
    SDL_zero(wantedSpec);
    wantedSpec.freq = sampleRate;                                               // 设置外部流采样率
    wantedSpec.format = AUDIO_S16SYS;                                           // 16 位系统字节序有符号整数 PCM
    wantedSpec.channels = static_cast<Uint8>(channels);                         // 设置外部流声道数
    wantedSpec.samples = 1024;                                                  // 每次回调请求的采样点数
    wantedSpec.callback = reinterpret_cast<SDL_AudioCallback>(audioCallback);   // 绑定静态拉取回调函数
    wantedSpec.userdata = this;                                                 // 传递当前对象指针给回调

    if (d->audioDevice > 0) {
        SDL_CloseAudioDevice(d->audioDevice);
    }
    d->audioDevice = SDL_OpenAudioDevice(nullptr, 0, &wantedSpec, nullptr, 0);  // 打开默认音频输出设备
    if (d->audioDevice > 0) {
        std::lock_guard<std::mutex> locker(d->bufferMutex);
        d->pcmBuffer.clear();                                                   // 清空残留旧音频缓存
        SDL_PauseAudioDevice(d->audioDevice, 0);                                // 激活声卡，开始周期性触发 audioCallback
    }
}

void AudioProcessor::audioCallback(void* userdata, unsigned char* stream, int len) {
    AudioProcessor* decoder = static_cast<AudioProcessor*>(userdata);
    decoder->readPcmData(stream, len);
}

void AudioProcessor::readPcmData(unsigned char* stream, int len) {
    SDL_memset(stream, 0, len);                                                 // 先用静音数据(0)清零，防止无数据时产生刺耳爆音

    std::lock_guard<std::mutex> locker(d->bufferMutex);
    if (d->pcmBuffer.empty()) {
        return;                                                                 // 缓冲暂无数据，直接保持静音返回
    }

    int copyLen = (int)d->pcmBuffer.size() > len ? len : (int)d->pcmBuffer.size();
    SDL_memcpy(stream, d->pcmBuffer.data(), copyLen);
    d->pcmBuffer.erase(d->pcmBuffer.begin(), d->pcmBuffer.begin() + copyLen);   // 移除已消费的数据
}

void AudioProcessor::run() {
    AVFormatContext* fmtCtx = nullptr;                                          // 解封装上下文
    AVCodecContext* codecCtx = nullptr;                                         // 音频解码器上下文
    SwrContext* swrCtx = nullptr;                                               // 音频重采样上下文
    AVPacket* packet = nullptr;                                                 // 压缩音频包
    AVFrame* frame = nullptr;                                                   // 解码后原始音频帧

    std::string pathStr = m_filePath.toStdString();
    if (avformat_open_input(&fmtCtx, pathStr.c_str(), nullptr, nullptr) != 0) { // 打开媒体文件
        qDebug() << "无法打开文件:" << m_filePath;
        return;
    }

    if (avformat_find_stream_info(fmtCtx, nullptr) < 0) {                       // 读取文件流信息
        avformat_close_input(&fmtCtx);
        return;
    }

    int audioStreamIdx = -1;
    for (unsigned int i = 0; i < fmtCtx->nb_streams; ++i) {
        if (fmtCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {   // 查找音频流索引
            audioStreamIdx = i;
            break;
        }
    }

    if (audioStreamIdx == -1) {                                                 // 未找到音频轨则安全退出
        qDebug() << "未找到音频流";
        avformat_close_input(&fmtCtx);
        return;
    }

    AVStream* audioStream = fmtCtx->streams[audioStreamIdx];                    // 获取音频流对象
    AVCodecParameters* codecPar = audioStream->codecpar;                        // 获取编解码参数
    const AVCodec* codec = avcodec_find_decoder(codecPar->codec_id);            // 获取对应的音频解码器
    codecCtx = avcodec_alloc_context3(codec);                                   // 分配解码器上下文
    avcodec_parameters_to_context(codecCtx, codecPar);                          // 填充流参数到解码器上下文
    if (avcodec_open2(codecCtx, codec, nullptr) < 0) {                          // 打开解码器
        avcodec_free_context(&codecCtx);
        avformat_close_input(&fmtCtx);
        return;
    }

    SDL_AudioSpec wantedSpec;                                                   // 配置本地文件播放的 SDL 声卡参数
    SDL_zero(wantedSpec);
    wantedSpec.freq = 44100;                                                    // 统一输出采样率为 44.1kHz
    wantedSpec.format = AUDIO_S16SYS;                                           // 16 位有符号整数交错格式
    wantedSpec.channels = 2;                                                    // 双声道立体声
    wantedSpec.samples = 1024;                                                  // 单次回调采样点数
    wantedSpec.callback = reinterpret_cast<SDL_AudioCallback>(audioCallback);   // 绑定静态回调函数
    wantedSpec.userdata = this;

    if (d->audioDevice > 0) {
        SDL_CloseAudioDevice(d->audioDevice);                                   // 关闭已有声卡句柄
    }
    d->audioDevice = SDL_OpenAudioDevice(nullptr, 0, &wantedSpec, nullptr, 0);  // 打开默认扬声器设备
    if (d->audioDevice == 0) {
        qDebug() << "打开声卡失败:" << SDL_GetError();
        avcodec_free_context(&codecCtx);
        avformat_close_input(&fmtCtx);
        return;
    }

    AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;                       // 目标声道布局：立体声
    AVSampleFormat outSampleFmt = AV_SAMPLE_FMT_S16;
    int outSampleRate = 44100;

    swr_alloc_set_opts2(                                                        // 分配并配置重采样器
        &swrCtx,
        &outLayout, outSampleFmt, outSampleRate,
        &codecCtx->ch_layout, codecCtx->sample_fmt, codecCtx->sample_rate,
        0, nullptr
    );
    swr_init(swrCtx);                                                           // 初始化重采样上下文

    packet = av_packet_alloc();
    frame = av_frame_alloc();

    int maxOutSamples = 4096;                                                   // 单帧重采样最大输出样本数估算值
    int outBufferSize = av_samples_get_buffer_size(nullptr, 2, maxOutSamples, outSampleFmt, 1); // 计算缓冲区大小
    uint8_t* outBuffer = (uint8_t*)av_malloc(outBufferSize);                    // 分配临时重采样输出缓冲区

    {
        std::lock_guard<std::mutex> locker(d->bufferMutex);
        d->pcmBuffer.clear();                                                   // 播放前清空遗留缓存
    }
    SDL_PauseAudioDevice(d->audioDevice, 0);                                    // 激活声卡开始拉取数据

    bool isEof = false;

    while (!m_stopFlag) {                                                       // 解码主循环
        if (m_seekReq) {                                                        // 优先响应 Seek 跳转请求
            int64_t targetTimestamp = (int64_t)(m_seekTargetSec / av_q2d(audioStream->time_base));  // 秒数转流时间戳

            if (av_seek_frame(fmtCtx, audioStreamIdx, targetTimestamp, AVSEEK_FLAG_BACKWARD) >= 0) {// 向后查找最近关键包
                avcodec_flush_buffers(codecCtx);                                // 冲刷解码器内部残留旧帧，消除破音/残音

                std::lock_guard<std::mutex> locker(d->bufferMutex);
                d->pcmBuffer.clear();                                           // 清空声卡待播队列，确保跳转瞬间生效

                isEof = false;                                                  // 清除末尾标记，允许继续向后读取
            }
            m_seekReq = false;                                                  // 复位 Seek 请求标志
        }

        if (isEof) {                                                            // 已播至末尾时挂起等待 (保留线程以响应用户回拉 Seek)
            QThread::msleep(10);
            continue;
        }

        int ret = av_read_frame(fmtCtx, packet);                                // 从文件读取一包压缩数据
        if (ret < 0) {
            if (ret == AVERROR_EOF) {
                isEof = true;                                                   // 标记已达文件末尾
            }
            continue;
        }

        if (packet->stream_index == audioStreamIdx) {                           // 仅处理目标音频流
            if (avcodec_send_packet(codecCtx, packet) == 0) {                   // 送入解码器
                while (avcodec_receive_frame(codecCtx, frame) == 0) {           // 循环取出所有解码出的音频帧
                    if (m_stopFlag || m_seekReq) break;                         // 若收到停止或跳转请求，立刻打断内层解码

                    int realOutSamples = swr_convert(                           // 执行重采样转换为标准 S16 立体声
                        swrCtx,
                        &outBuffer, maxOutSamples,
                        (const uint8_t**)frame->data, frame->nb_samples
                    );

                    if (realOutSamples > 0) {
                        int pcmSize = realOutSamples * 2 * sizeof(int16_t);     // 计算有效 PCM 字节长度

                        double pts = 0.0;                                       // 计算当前音频帧时间戳 (秒)
                        if (frame->pts != AV_NOPTS_VALUE) {
                            pts = frame->pts * av_q2d(audioStream->time_base);
                        }

                        AudioFrame aFrame;                                      // 组装深拷贝音频帧并向外传输
                        aFrame.pcmData.assign(outBuffer, outBuffer + pcmSize);
                        aFrame.sampleRate = outSampleRate;
                        aFrame.channels = 2;
                        aFrame.pts = pts;
                        emit frameReady(aFrame);                                // 发射帧就绪信号给外部

                        pushPcmData(outBuffer, pcmSize);                        // 调用统一推流接口，复制进 SDL 播放缓冲队列
                    }
                }
            }
        }
        av_packet_unref(packet);                                                // 释放当前数据包引用计数
    }

    av_free(outBuffer);                                                         // 释放重采样临时缓冲
    av_frame_free(&frame);
    av_packet_free(&packet);
    swr_free(&swrCtx);                                                          // 释放重采样上下文
    avcodec_free_context(&codecCtx);                                            // 释放解码器上下文
    avformat_close_input(&fmtCtx);                                              // 关闭文件输入并释放解封装上下文
}