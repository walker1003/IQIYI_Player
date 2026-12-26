#pragma once

#include <QObject>                                              // Qt 对象基类
#include <QString>                                              // Qt 字符串类
#include <vector>                                               // 标准动态数组
#include <cstdint>                                              // 标准定长整型
#include "mediaprocessor_global.h"                              // 动态库导入导出宏

enum class MediaType {                                          // 当前正在处理的媒体类型枚举
    None = 0,                                                   // 空闲/未加载状态
    Image,                                                      // 静态图片 (交由 ImageProcessor)
    Audio,                                                      // 纯音频文件 (交由 AudioProcessor)
    Video                                                       // 视频文件 (交由 VideoProcessor)
};

struct MediaVideoFrame {                                        // 统一对外输出的视频/图片 RGBA 帧结构
    std::vector<uint8_t> rgbaData;                              // 4 字节 RGBA 像素数据 (对齐 GLRenderWidget)
    int width = 0;                                              // 画面宽度
    int height = 0;                                             // 画面高度
    double pts = 0.0;                                           // 时间戳 (图片固定为 0.0)
};

struct MediaAudioFrame {                                        // 统一对外输出的音频 PCM 帧结构
    std::vector<uint8_t> pcmData;                               // S16 交错 PCM 数据
    int sampleRate = 44100;                                     // 采样率
    int channels = 2;                                           // 声道数
    double pts = 0.0;                                           // 时间戳 (秒)
};

class MEDIAPROCESSOR_API MediaProcessor : public QObject {      // 统一媒体分流与播放总控引擎
    Q_OBJECT

public:
    explicit MediaProcessor(QObject* parent = nullptr);         // 构造函数 (初始化子引擎并转发信号)
    ~MediaProcessor() override;                                 // 析构函数

    static MediaType detectMediaType(const QString& filePath);  // 静态工具：根据文件后缀名识别媒体类型

    MediaType playFile(const QString& filePath);                // 统一播放入口：自动分流图片/音频/视频 (返回实际命中的类型)
    void stop();                                                // 统一停止入口：自动关闭当前正在运行的所有引擎
    void seek(double targetSec);                                // 统一跳转入口 (仅对音/视频生效)
    void setPaused(bool paused);                                // 统一暂停/恢复入口

    MediaType currentMediaType() const;                         // 获取当前正在播放的媒体类型
    double getDuration() const;                                 // 获取当前媒体总时长 (图片返回 0.0)

    // 预留外部实时流直通接口 (如 NDI 拉流直接送给底层渲染与声卡)
    void startExternalStream(int sampleRate, int channels);     // 开启外部流模式 (关闭本地文件并打开声卡)
    void pushExternalVideo(const uint8_t* rgbaData, int size, int width, int height, double pts = 0.0); // 推入外部 RGBA 帧上屏
    void pushExternalAudio(const uint8_t* pcmData, int size);   // 推入外部 PCM 数据发声

signals:
    void sigMediaTypeChanged(MediaType type);                   // 媒体类型切换通知 (如界面据此决定显示/隐藏进度条)
    void sigVideoFrameReady(const MediaVideoFrame& frame);      // 画面帧就绪信号 (图片解码完成 或 视频同步渲染帧)
    void sigAudioFrameReady(const MediaAudioFrame& frame);      // 音频帧就绪信号 (供 NDI / RTSP / RTMP 推流使用)
    void sigDurationChanged(double totalSec);                   // 总时长解析完成信号 (图片为 0.0)
    void sigPositionChanged(double currentSec);                 // 当前实时播放进度信号 (单位：秒，统一驱动进度条和倒计时)
    void sigMediaFinished();                                    // 音/视频播放结束信号
    void sigMediaError(const QString& errorMsg);                // 错误提示信号 (如不支持的格式或图片解码失败)

private:
    struct MediaProcessorPrivate;                               // PIMPL 前置声明：向 Player 彻底隐藏三个子模块头文件
    MediaProcessorPrivate* d;                                   // 私有实现指针
};