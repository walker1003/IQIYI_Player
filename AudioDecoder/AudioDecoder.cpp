#include "AudioDecoder.h"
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

struct AudioDecoder::AudioDecoderPrivate {
    SDL_AudioDeviceID audioDevice = 0;
    std::vector<uint8_t> pcmBuffer;
    std::mutex bufferMutex;
};

AudioDecoder::AudioDecoder(QObject* parent)
    : QThread(parent)
    , d(new AudioDecoderPrivate())
{
    // 【新增】注册 AudioFrame 元类型，支持跨线程信号槽
    qRegisterMetaType<AudioFrame>("AudioFrame");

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

void AudioDecoder::seek(double targetSec) {
    if (targetSec < 0.0) targetSec = 0.0;
    m_seekTargetSec = targetSec;
    m_seekReq = true;
}

// 【新增实现：帧复制推流接口，带缓冲区满载等待控制】
void AudioDecoder::pushPcmData(const uint8_t* data, int len) {
    if (!data || len <= 0) return;

    while (!m_stopFlag && !m_seekReq) {
        {
            std::lock_guard<std::mutex> locker(d->bufferMutex);
            // 维持约 1 秒左右的音频队列（44100 * 2通道 * 2字节）
            if (d->pcmBuffer.size() < 44100 * 4) {
                // 执行帧复制（深拷贝）入队
                d->pcmBuffer.insert(d->pcmBuffer.end(), data, data + len);
                break;
            }
        }
        QThread::msleep(5);
    }
}

void AudioDecoder::pushAudioFrame(const AudioFrame& frame) {
    if (!frame.pcmData.empty()) {
        pushPcmData(frame.pcmData.data(), static_cast<int>(frame.pcmData.size()));
    }
}

void AudioDecoder::startExternalAudio(int sampleRate, int channels) {
    stop();
    wait();

    m_stopFlag = false;
    m_seekReq = false;

    SDL_AudioSpec wantedSpec;
    SDL_zero(wantedSpec);
    wantedSpec.freq = sampleRate;
    wantedSpec.format = AUDIO_S16SYS;
    wantedSpec.channels = static_cast<Uint8>(channels);
    wantedSpec.samples = 1024;
    wantedSpec.callback = reinterpret_cast<SDL_AudioCallback>(audioCallback);
    wantedSpec.userdata = this;

    if (d->audioDevice > 0) {
        SDL_CloseAudioDevice(d->audioDevice);
    }
    d->audioDevice = SDL_OpenAudioDevice(nullptr, 0, &wantedSpec, nullptr, 0);
    if (d->audioDevice > 0) {
        std::lock_guard<std::mutex> locker(d->bufferMutex);
        d->pcmBuffer.clear();
        SDL_PauseAudioDevice(d->audioDevice, 0); // 立刻激活声卡拉取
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
            int64_t targetTimestamp = (int64_t)(m_seekTargetSec / av_q2d(audioStream->time_base));

            if (av_seek_frame(fmtCtx, audioStreamIdx, targetTimestamp, AVSEEK_FLAG_BACKWARD) >= 0) {
                avcodec_flush_buffers(codecCtx);

                std::lock_guard<std::mutex> locker(d->bufferMutex);
                d->pcmBuffer.clear();

                isEof = false;
            }
            m_seekReq = false;
        }

        // ==================== 2. 处理播放结束等待 ====================
        if (isEof) {
            QThread::msleep(10);
            continue;
        }

        // ==================== 3. 正常读取与解码数据包 ====================
        int ret = av_read_frame(fmtCtx, packet);
        if (ret < 0) {
            if (ret == AVERROR_EOF) {
                isEof = true;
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

                        // 【新增】计算音频时间戳
                        double pts = 0.0;
                        if (frame->pts != AV_NOPTS_VALUE) {
                            pts = frame->pts * av_q2d(audioStream->time_base);
                        }

                        // 【新增：发射帧复制信号】深拷贝给外部观察者
                        AudioFrame aFrame;
                        aFrame.pcmData.assign(outBuffer, outBuffer + pcmSize);
                        aFrame.sampleRate = outSampleRate;
                        aFrame.channels = 2;
                        aFrame.pts = pts;
                        emit frameReady(aFrame);

                        // 【使用统一推流接口】将数据复制推入 SDL 播放队列
                        pushPcmData(outBuffer, pcmSize);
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