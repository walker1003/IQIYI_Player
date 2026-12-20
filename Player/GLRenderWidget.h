#pragma once
#include <QOpenGLWidget>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <vector>

class GLRenderWidget : public QOpenGLWidget, protected QOpenGLFunctions {
    Q_OBJECT
public:
    explicit GLRenderWidget(QWidget* parent = nullptr);
    ~GLRenderWidget() override;
    void renderFrame(const std::vector<uint8_t>& rgbData, int width, int height);   // 接收解码后的像素数据并触发屏幕重绘

protected:
    void initializeGL() override;                                                   // OpenGL 初始化回调 (仅在创建上下文后执行一次，用于编译着色器与建纹理)
    void resizeGL(int w, int h) override;                                           // 控件尺寸变化回调 (更新视口大小)
    void paintGL() override;                                                        // 核心渲染回调 (每次 update() 触发时执行 GPU 绘制)
    
private:
    QOpenGLShaderProgram m_program;                                                 // GPU 着色器程序对象 (管理顶点与片元着色器)
    GLuint m_textureId = 0;                                                         // 显卡中的 2D 纹理对象句柄 ID
    GLuint m_vbo = 0;                                                               // 顶点缓冲对象 (VBO) 句柄 ID，用于存放矩形顶点与纹理坐标

    std::vector<uint8_t> m_currentFrameData;                                        // 当前待渲染帧的像素数据缓存
    int m_videoWidth = 0;                                                           // 当前帧图像宽度
    int m_videoHeight = 0;                                                          // 当前帧图像高度
    bool m_hasNewFrame = false;                                                     // 是否有新帧到达标志 (避免窗口大小变化重绘时重复上传同一帧纹理)
};