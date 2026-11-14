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

// 内部实现结构体：把所有 SDL 变量和互斥锁藏在这里！
struct AudioDecoder::AudioDecoderPrivate {
    SDL_AudioDeviceID audioDevice = 0;
    std::vector<uint8_t> pcmBuffer;
    std::mutex bufferMutex;
};

AudioDecoder::AudioDecoder(QObject* parent)
    : QThread(parent)
    , d(new AudioDecoderPrivate())
{
    // 初始化 SDL 音频子系统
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
    start();
}

void AudioDecoder::stop() {
    m_stopFlag = true;
    if (d && d->audioDevice > 0) {
        SDL_PauseAudioDevice(d->audioDevice, 1);
    }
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

    AVCodecParameters* codecPar = fmtCtx->streams[audioStreamIdx]->codecpar;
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

    while (!m_stopFlag && av_read_frame(fmtCtx, packet) >= 0) {
        if (packet->stream_index == audioStreamIdx) {
            if (avcodec_send_packet(codecCtx, packet) == 0) {
                while (avcodec_receive_frame(codecCtx, frame) == 0) {
                    int realOutSamples = swr_convert(
                        swrCtx,
                        &outBuffer, maxOutSamples,
                        (const uint8_t**)frame->data, frame->nb_samples
                    );

                    if (realOutSamples > 0) {
                        int pcmSize = realOutSamples * 2 * sizeof(int16_t);

                        while (!m_stopFlag) {
                            {
                                std::lock_guard<std::mutex> locker(d->bufferMutex);
                                if (d->pcmBuffer.size() < 44100 * 4) {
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

    // 播放尾音
    while (!m_stopFlag) {
        {
            std::lock_guard<std::mutex> locker(d->bufferMutex);
            if (d->pcmBuffer.empty()) break;
        }
        QThread::msleep(10);
    }

    av_free(outBuffer);
    av_frame_free(&frame);
    av_packet_free(&packet);
    swr_free(&swrCtx);
    avcodec_free_context(&codecCtx);
    avformat_close_input(&fmtCtx);
}