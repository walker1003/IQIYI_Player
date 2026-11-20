#include "AudioDecoder.h"
#include <QDebug>
#include <vector>
#include <mutex>

// SDL 相关定义与头文件（仅在 .cpp 内部使用）
#define SDL_MAIN_HANDLED
#include <SDL.h>

// FFmpeg 相关头文件
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
}

#pragma comment(lib, "SDL2.lib")
#pragma comment(lib, "swresample.lib")

// 内部实现结构体
struct AudioDecoder::AudioDecoderPrivate {
    SDL_AudioDeviceID audioDevice = 0;
    std::vector<uint8_t> pcmBuffer;
    std::mutex bufferMutex;
};

AudioDecoder::AudioDecoder(QObject* parent)
    : QThread(parent)
    , d(new AudioDecoderPrivate())
{
    if (SDL_Init(SDL_INIT_AUDIO) < 0) {
        qDebug() << "SDL 初始化失败:" << SDL_GetError();
    }
}

AudioDecoder::~AudioDecoder() {
    stop();
    wait();

    if (d->audioDevice > 0) {
        SDL_CloseAudioDevice(d->audioDevice);
    }
    SDL_Quit();

    delete d;
    d = nullptr;
}

void AudioDecoder::playFile(const QString& filePath) {
    stop();
    wait();

    m_filePath = filePath;
    m_stopFlag = false;
    m_seekReq = false;
    start();
}

void AudioDecoder::stop() {
    m_stopFlag = true;
    if (d && d->audioDevice > 0) {
        SDL_PauseAudioDevice(d->audioDevice, 1);
    }
}

// 【新增】外部调用的 seek 接口
void AudioDecoder::seek(double targetSec) {
    if (targetSec < 0.0) targetSec = 0.0;
    m_seekTargetSec = targetSec;
    m_seekReq = true; // 发起跳转请求，由 run 线程安全处理
}

void AudioDecoder::audioCallback(void* userdata, unsigned char* stream, int len) {
    AudioDecoder* decoder = static_cast<AudioDecoder*>(userdata);
    decoder->readPcmData(stream, len);
}

void AudioDecoder::readPcmData(unsigned char* stream, int len) {
    SDL_memset(stream, 0, len);

    std::lock_guard<std::mutex> locker(d->bufferMutex);
    if (d->pcmBuffer.empty()) {
        return;
    }

    int copyLen = (int)d->pcmBuffer.size() > len ? len : (int)d->pcmBuffer.size();
    SDL_memcpy(stream, d->pcmBuffer.data(), copyLen);
    d->pcmBuffer.erase(d->pcmBuffer.begin(), d->pcmBuffer.begin() + copyLen);
}

void AudioDecoder::run() {
    AVFormatContext* fmtCtx = nullptr;
    AVCodecContext* codecCtx = nullptr;
    SwrContext* swrCtx = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;

    std::string pathStr = m_filePath.toStdString();
    if (avformat_open_input(&fmtCtx, pathStr.c_str(), nullptr, nullptr) != 0) {
        qDebug() << "无法打开文件:" << m_filePath;
        return;
    }

    if (avformat_find_stream_info(fmtCtx, nullptr) < 0) {
        avformat_close_input(&fmtCtx);
        return;
    }

    int audioStreamIdx = -1;
    for (unsigned int i = 0; i < fmtCtx->nb_streams; ++i) {
        if (fmtCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) {
            audioStreamIdx = i;
            break;
        }
    }

    if (audioStreamIdx == -1) {
        qDebug() << "未找到音频流";
        avformat_close_input(&fmtCtx);
        return;
    }

    AVStream* audioStream = fmtCtx->streams[audioStreamIdx];
    AVCodecParameters* codecPar = audioStream->codecpar;
    const AVCodec* codec = avcodec_find_decoder(codecPar->codec_id);
    codecCtx = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(codecCtx, codecPar);
    if (avcodec_open2(codecCtx, codec, nullptr) < 0) {
        avcodec_free_context(&codecCtx);
        avformat_close_input(&fmtCtx);
        return;
    }

    // 配置 SDL
    SDL_AudioSpec wantedSpec;
    SDL_zero(wantedSpec);
    wantedSpec.freq = 44100;
    wantedSpec.format = AUDIO_S16SYS;
    wantedSpec.channels = 2;
    wantedSpec.samples = 1024;
    wantedSpec.callback = reinterpret_cast<SDL_AudioCallback>(audioCallback);
    wantedSpec.userdata = this;

    if (d->audioDevice > 0) {
        SDL_CloseAudioDevice(d->audioDevice);
    }
    d->audioDevice = SDL_OpenAudioDevice(nullptr, 0, &wantedSpec, nullptr, 0);
    if (d->audioDevice == 0) {
        qDebug() << "打开声卡失败:" << SDL_GetError();
        avcodec_free_context(&codecCtx);
        avformat_close_input(&fmtCtx);
        return;
    }

    // 配置 FFmpeg 重采样
    AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;
    AVSampleFormat outSampleFmt = AV_SAMPLE_FMT_S16;
    int outSampleRate = 44100;

    swr_alloc_set_opts2(
        &swrCtx,
        &outLayout, outSampleFmt, outSampleRate,
        &codecCtx->ch_layout, codecCtx->sample_fmt, codecCtx->sample_rate,
        0, nullptr
    );
    swr_init(swrCtx);

    packet = av_packet_alloc();
    frame = av_frame_alloc();

    int maxOutSamples = 4096;
    int outBufferSize = av_samples_get_buffer_size(nullptr, 2, maxOutSamples, outSampleFmt, 1);
    uint8_t* outBuffer = (uint8_t*)av_malloc(outBufferSize);

    {
        std::lock_guard<std::mutex> locker(d->bufferMutex);
        d->pcmBuffer.clear();
    }
    SDL_PauseAudioDevice(d->audioDevice, 0); // 启动声卡

    bool isEof = false;

    // 解码主循环
    while (!m_stopFlag) {
        // ==================== 1. 处理 Seek 请求 ====================
        if (m_seekReq) {
            // 计算音频流时间基准对应的时间戳
            int64_t targetTimestamp = (int64_t)(m_seekTargetSec / av_q2d(audioStream->time_base));

            // 执行跳转（AVSEEK_FLAG_BACKWARD 定位到前一个关键帧）
            if (av_seek_frame(fmtCtx, audioStreamIdx, targetTimestamp, AVSEEK_FLAG_BACKWARD) >= 0) {
                // 【核心】冲刷解码器缓存，清空旧数据
                avcodec_flush_buffers(codecCtx);

                // 【核心】清空声卡缓冲区，立即停止播放旧数据
                std::lock_guard<std::mutex> locker(d->bufferMutex);
                d->pcmBuffer.clear();

                isEof = false; // 重置 EOF 状态，允许继续读取
            }
            m_seekReq = false;
        }

        // ==================== 2. 处理播放结束等待 ====================
        if (isEof) {
            // 已读完所有文件数据，等待用户 Seek 回跳或停止
            QThread::msleep(10);
            continue;
        }

        // ==================== 3. 正常读取与解码数据包 ====================
        int ret = av_read_frame(fmtCtx, packet);
        if (ret < 0) {
            if (ret == AVERROR_EOF) {
                isEof = true; // 到达末尾
            }
            continue;
        }

        if (packet->stream_index == audioStreamIdx) {
            if (avcodec_send_packet(codecCtx, packet) == 0) {
                while (avcodec_receive_frame(codecCtx, frame) == 0) {
                    if (m_stopFlag || m_seekReq) break;

                    int realOutSamples = swr_convert(
                        swrCtx,
                        &outBuffer, maxOutSamples,
                        (const uint8_t**)frame->data, frame->nb_samples
                    );

                    if (realOutSamples > 0) {
                        int pcmSize = realOutSamples * 2 * sizeof(int16_t);

                        // 控制缓冲队列大小，生产过剩时微休眠
                        // 当有 seek 请求时立即 break 退出休眠，保证 Seek 响应极速
                        while (!m_stopFlag && !m_seekReq) {
                            {
                                std::lock_guard<std::mutex> locker(d->bufferMutex);
                                if (d->pcmBuffer.size() < 44100 * 4) { // 限制约 1 秒缓存
                                    d->pcmBuffer.insert(d->pcmBuffer.end(), outBuffer, outBuffer + pcmSize);
                                    break;
                                }
                            }
                            QThread::msleep(5);
                        }
                    }
                }
            }
        }
        av_packet_unref(packet);
    }

    av_free(outBuffer);
    av_frame_free(&frame);
    av_packet_free(&packet);
    swr_free(&swrCtx);
    avcodec_free_context(&codecCtx);
    avformat_close_input(&fmtCtx);
}