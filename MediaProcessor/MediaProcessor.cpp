#include "MediaProcessor.h"
#include "../ImageProcessor/ImageProcessor.h"                   // 引入图片处理器头文件
#include "../AudioProcessor/AudioProcessor.h"                   // 引入纯音频处理器头文件
#include "../VideoProcessor/VideoProcessor.h"                   // 引入视频处理器头文件
#include <QFileInfo>                                            // Qt 文件信息工具 (提取后缀名)
#include <QStringList>                                          // 字符串列表 (存放支持的格式后缀)
#include <QDebug>                                               // 调试日志
#include <cmath>                                                // 数学函数 (std::abs 进度节流用)

struct MediaProcessor::MediaProcessorPrivate {                  // PIMPL 私有结构体：持有各独立播放子引擎
    AudioProcessor* audioProcessor = nullptr;                   // 纯音频引擎实例
    VideoProcessor* videoProcessor = nullptr;                   // 视频引擎实例

    MediaType currentType = MediaType::None;                    // 当前激活的媒体类型
    double lastVideoEmitPosSec = -1.0;                          // 视频进度节流缓存 (避免 60fps 高频刷新 UI 控件)
};

MediaProcessor::MediaProcessor(QObject* parent)
    : QObject(parent)
    , d(new MediaProcessorPrivate())
{
    qRegisterMetaType<MediaType>("MediaType");                  // 注册自定义枚举与结构体以支持跨线程信号槽
    qRegisterMetaType<MediaVideoFrame>("MediaVideoFrame");
    qRegisterMetaType<MediaAudioFrame>("MediaAudioFrame");

    d->audioProcessor = new AudioProcessor(this);               // 实例化纯音频子引擎
    d->videoProcessor = new VideoProcessor(this);               // 实例化视频子引擎

    // ==================== 1. 绑定 AudioProcessor 信号转发 ====================
    connect(d->audioProcessor, &AudioProcessor::sigDurationChanged, this, [this](double totalSec) {
        if (d->currentType == MediaType::Audio) {
            emit sigDurationChanged(totalSec);                  // 转发纯音频总时长
        }
        });

    connect(d->audioProcessor, &AudioProcessor::sigPositionChanged, this, [this](double curSec) {
        if (d->currentType == MediaType::Audio) {
            emit sigPositionChanged(curSec);                    // 转发纯音频播放进度
        }
        });

    connect(d->audioProcessor, &AudioProcessor::frameReady, this, [this](const AudioFrame& frame) {
        if (d->currentType == MediaType::Audio) {
            MediaAudioFrame ma;
            ma.pcmData = frame.pcmData;
            ma.sampleRate = frame.sampleRate;
            ma.channels = frame.channels;
            ma.pts = frame.pts;
            emit sigAudioFrameReady(ma);                        // 转发纯音频 PCM 帧给推流模块
        }
        });

    connect(d->audioProcessor, &AudioProcessor::sigAudioFinished, this, [this]() {
        if (d->currentType == MediaType::Audio) {
            emit sigMediaFinished();                            // 转发音频播完通知
        }
        });

    // ==================== 2. 绑定 VideoProcessor 信号转发 ====================
    connect(d->videoProcessor, &VideoProcessor::sigDurationChanged, this, [this](double totalSec) {
        if (d->currentType == MediaType::Video) {
            emit sigDurationChanged(totalSec);                  // 转发视频总时长
        }
        });

    connect(d->videoProcessor, &VideoProcessor::frameReady, this, [this](const VideoFrame& frame) {
        if (d->currentType == MediaType::Video) {
            MediaVideoFrame mv;
            mv.rgbaData = frame.rgbaData;
            mv.width = frame.width;
            mv.height = frame.height;
            mv.pts = frame.pts;
            emit sigVideoFrameReady(mv);                        // 转发同步后的 RGBA 画面给 OpenGL 及推流模块

            // 节流发射视频进度 (每变化 >= 0.08 秒才刷新一次进度条和倒计时，减轻 UI 线程重绘压力)
            if (d->lastVideoEmitPosSec < 0.0 || std::abs(frame.pts - d->lastVideoEmitPosSec) >= 0.08) {
                d->lastVideoEmitPosSec = frame.pts;
                emit sigPositionChanged(frame.pts);
            }
        }
        });

    connect(d->videoProcessor, &VideoProcessor::audioFrameReady, this, [this](const VideoAudioFrame& frame) {
        if (d->currentType == MediaType::Video) {
            MediaAudioFrame ma;
            ma.pcmData = frame.pcmData;
            ma.sampleRate = frame.sampleRate;
            ma.channels = frame.channels;
            ma.pts = frame.pts;
            emit sigAudioFrameReady(ma);                        // 转发视频伴音 PCM 帧给推流模块
        }
        });

    connect(d->videoProcessor, &VideoProcessor::sigVideoFinished, this, [this]() {
        if (d->currentType == MediaType::Video) {
            emit sigMediaFinished();                            // 转发视频播完通知
        }
        });
}

MediaProcessor::~MediaProcessor() {
    stop();                                                     // 析构前先停止所有子引擎
    delete d;
    d = nullptr;
}

MediaType MediaProcessor::detectMediaType(const QString& filePath) {
    QString suffix = QFileInfo(filePath).suffix().toLower();    // 提取小写文件后缀名 (不含点号)

    static const QStringList imageExts = { "jpg", "jpeg", "png", "bmp", "webp", "gif", "tiff", "ico" };
    static const QStringList audioExts = { "mp3", "wav", "flac", "aac", "ogg", "m4a", "wma", "opus", "ape" };
    static const QStringList videoExts = { "mp4", "mkv", "avi", "flv", "mov", "ts", "wmv", "rmvb", "webm", "m4v", "mpg", "mpeg", "3gp" };

    if (imageExts.contains(suffix)) return MediaType::Image;    // 命中图片格式
    if (audioExts.contains(suffix)) return MediaType::Audio;    // 命中纯音频格式
    if (videoExts.contains(suffix)) return MediaType::Video;    // 命中视频格式
    return MediaType::None;                                     // 未知格式
}

MediaType MediaProcessor::playFile(const QString& filePath) {
    stop();                                                     // 【核心】分流切换前先强制停止旧任务，确保音/视频绝不互斥串音

    if (filePath.isEmpty()) return MediaType::None;

    MediaType type = detectMediaType(filePath);                 // 自动识别类型
    if (type == MediaType::None) {
        emit sigMediaError(QString("不支持的媒体文件格式: %1").arg(QFileInfo(filePath).suffix()));
        return MediaType::None;
    }

    d->currentType = type;                                      // 更新当前媒体类型状态
    d->lastVideoEmitPosSec = -1.0;                              // 重置进度节流记录
    emit sigMediaTypeChanged(type);                             // 通知 UI 当前已切换的媒体类型

    switch (type) {
    case MediaType::Image: {                                    // 分流 1：调用 ImageProcessor 静态解码图片
        ImageFrame img = ImageProcessor::decode(filePath);
        if (!img.isValid) {
            d->currentType = MediaType::None;
            emit sigMediaError("图片解码失败，请检查文件是否损坏！");
            return MediaType::None;
        }
        emit sigDurationChanged(0.0);                           // 图片无时长概念，归零通知
        emit sigPositionChanged(0.0);

        MediaVideoFrame mv;
        mv.rgbaData = std::move(img.rgbaData);                  // 移动语义零拷贝转发 RGBA 像素给 OpenGL
        mv.width = img.width;
        mv.height = img.height;
        mv.pts = 0.0;
        emit sigVideoFrameReady(mv);
        break;
    }

    case MediaType::Audio: {                                    // 分流 2：调用 AudioProcessor 播放纯音频
        d->audioProcessor->playFile(filePath);
        break;
    }

    case MediaType::Video: {                                    // 分流 3：调用 VideoProcessor 播放音视频
        d->videoProcessor->playFile(filePath);
        break;
    }

    default:
        break;
    }

    return d->currentType;
}

void MediaProcessor::stop() {
    d->currentType = MediaType::None;
    d->lastVideoEmitPosSec = -1.0;
    if (d->videoProcessor) d->videoProcessor->stop();           // 停止视频引擎
    if (d->audioProcessor) d->audioProcessor->stop();           // 停止音频引擎
}

void MediaProcessor::seek(double targetSec) {
    if (d->currentType == MediaType::Video) {
        d->lastVideoEmitPosSec = -1.0;                          // Seek 后强制允许立刻刷新下一帧进度
        d->videoProcessor->seek(targetSec);
    }
    else if (d->currentType == MediaType::Audio) {
        d->audioProcessor->seek(targetSec);
    }
}

void MediaProcessor::setPaused(bool paused) {
    if (d->currentType == MediaType::Video) {
        d->videoProcessor->setPaused(paused);
    }
    else if (d->currentType == MediaType::Audio) {
        d->audioProcessor->setPaused(paused);
    }
}

MediaType MediaProcessor::currentMediaType() const {
    return d->currentType;
}

double MediaProcessor::getDuration() const {
    if (d->currentType == MediaType::Video) {
        return d->videoProcessor->getDuration();
    }
    else if (d->currentType == MediaType::Audio) {
        return d->audioProcessor->getDuration();
    }
    return 0.0;
}

void MediaProcessor::startExternalStream(int sampleRate, int channels) {
    stop();                                                     // 关闭正在播放的本地文件
    d->currentType = MediaType::Video;                          // 外部实时流按音视频双通道模式对待
    d->audioProcessor->startExternalAudio(sampleRate, channels);// 按外部流采样率打开声卡
}

void MediaProcessor::pushExternalVideo(const uint8_t* rgbaData, int size, int width, int height, double pts) {
    d->videoProcessor->pushRgbaData(rgbaData, size, width, height, pts);
}

void MediaProcessor::pushExternalAudio(const uint8_t* pcmData, int size) {
    d->audioProcessor->pushPcmData(pcmData, size);
}