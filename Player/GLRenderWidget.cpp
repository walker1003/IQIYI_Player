#include "GLRenderWidget.h"

// 顶点着色器源码：负责把矩形顶点映射到屏幕坐标并传递纹理坐标
static const char* vertexShaderSource = R"(
    #version 330 core
    layout(location = 0) in vec2 aPos;
    layout(location = 1) in vec2 aTexCoord;
    out vec2 TexCoord;
    void main() {
        gl_Position = vec4(aPos, 0.0, 1.0);
        TexCoord = aTexCoord;
    }
)"; // aPos 接收顶点坐标，aTexCoord 接收贴图坐标并输出给片元着色器

// 片元着色器源码：负责从 GPU 纹理中采样每个像素的颜色值
static const char* fragmentShaderSource = R"(
    #version 330 core
    in vec2 TexCoord;
    out vec4 FragColor;
    uniform sampler2D uTexture;
    void main() {
        FragColor = texture(uTexture, TexCoord);
    }
)"; // 通过 uTexture 采样器按 TexCoord 坐标读取 RGBA 颜色输出

GLRenderWidget::GLRenderWidget(QWidget* parent) : QOpenGLWidget(parent) {}

GLRenderWidget::~GLRenderWidget() {
    makeCurrent();                                                                      // 销毁 GPU 资源前必须激活当前 OpenGL 上下文，否则释放无效
    if (m_textureId) glDeleteTextures(1, &m_textureId);                                 // 从显存中删除 2D 纹理对象
    if (m_vbo) glDeleteBuffers(1, &m_vbo);                                              // 从显存中删除 VBO 顶点缓冲
    doneCurrent();                                                                      // 释放当前上下文占用
}

void GLRenderWidget::initializeGL() {
    initializeOpenGLFunctions();                                                        // 初始化当前平台的 OpenGL 函数指针 (必须最先调用)
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);                                               // 设置清屏背景色为纯黑色 (RGBA 0,0,0,1)

    m_program.addShaderFromSourceCode(QOpenGLShader::Vertex, vertexShaderSource);       // 加载并编译顶点着色器
    m_program.addShaderFromSourceCode(QOpenGLShader::Fragment, fragmentShaderSource);   // 加载并编译片元着色器
    m_program.link();                                                                   // 链接生成完整的 GPU 着色器程序

    static const float vertices[] = {                                                   // 铺满 NDC 标准化设备坐标 [-1, 1] 的矩形四个顶点
        -1.0f, -1.0f,  0.0f, 1.0f,                                                      // 左下角顶点 (-1, -1)，对应纹理左下角 (0, 1) (翻转 Y 轴防止倒置)
         1.0f, -1.0f,  1.0f, 1.0f,                                                      // 右下角顶点 ( 1, -1)，对应纹理右下角 (1, 1)
         1.0f,  1.0f,  1.0f, 0.0f,                                                      // 右上角顶点 ( 1,  1)，对应纹理右上角 (1, 0)
        -1.0f,  1.0f,  0.0f, 0.0f                                                       // 左上角顶点 (-1,  1)，对应纹理左上角 (0, 0)
    };

    glGenBuffers(1, &m_vbo);                                                            // 申请 1 个显存缓冲对象 (VBO)
    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);                                               // 绑定为当前顶点缓冲目标
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);          // 将顶点数组静态上传至显卡显存

    glGenTextures(1, &m_textureId);                                                     // 申请 1 个 GPU 纹理句柄
    glBindTexture(GL_TEXTURE_2D, m_textureId);                                          // 绑定为当前 2D 纹理操作目标
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);                   // 纹理缩小时采用双线性插值平滑过滤
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);                   // 纹理放大时采用双线性插值平滑过滤
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);                // 水平方向边缘拉伸钳位，防止边缘采样出现黑线/毛刺
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);                // 垂直方向边缘拉伸钳位
}

void GLRenderWidget::resizeGL(int w, int h) {
    glViewport(0, 0, w, h);                                                             // 窗口尺寸改变时重置默认 OpenGL 视口区域
}

void GLRenderWidget::paintGL() {
    int winWidth = this->width() * this->devicePixelRatio();                            // 获取实际物理像素宽度 (兼容 Windows 125%/150% 高分屏缩放)
    int winHeight = this->height() * this->devicePixelRatio();                          // 获取实际物理像素高度

    glViewport(0, 0, winWidth, winHeight);                                              // 先将视口覆盖整个控件物理区域
    glClear(GL_COLOR_BUFFER_BIT);                                                       // 用纯黑色清空整块画布 (形成四周自适应黑边底色)

    if (m_currentFrameData.empty() || m_videoWidth <= 0 || m_videoHeight <= 0) {        // 暂无有效图像数据时保持黑屏直接返回
        return;
    }

    float imgRatio = (float)m_videoWidth / (float)m_videoHeight;                        // 计算原始图像宽高比
    float winRatio = (float)winWidth / (float)winHeight;                                // 计算当前控件窗口宽高比

    int renderX = 0, renderY = 0;                                                       // 居中绘制区域起点坐标
    int renderW = winWidth, renderH = winHeight;                                        // 居中绘制区域宽高

    if (winRatio > imgRatio) {                                                          // 窗口比画面更宽 (如 16:9 播 4:3) -> 高度铺满，左右留黑边
        renderH = winHeight;
        renderW = (int)(winHeight * imgRatio);                                          // 按图像原比例反算目标宽度
        renderX = (winWidth - renderW) / 2;                                             // 水平居中偏移量
        renderY = 0;
    }
    else {                                                                              // 窗口比画面更高 -> 宽度铺满，上下留黑边
        renderW = winWidth;
        renderH = (int)(winWidth / imgRatio);                                           // 按图像原比例反算目标高度
        renderX = 0;
        renderY = (winHeight - renderH) / 2;                                            // 垂直居中偏移量
    }

    glViewport(renderX, renderY, renderW, renderH);                                     // 将绘制视口限定在等比居中的矩形区域内

    m_program.bind();                                                                   // 激活绑定着色器程序

    if (m_hasNewFrame) {                                                                // 仅当收到新解码帧时才向显卡上传新纹理数据
        glBindTexture(GL_TEXTURE_2D, m_textureId);                                      // 绑定目标纹理
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);                                          // 设置按 1 字节紧凑读取内存，彻底防止奇数分辨率画面斜切花屏
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, m_videoWidth, m_videoHeight, 0, GL_RGBA, GL_UNSIGNED_BYTE, m_currentFrameData.data());  // 上传 RGBA 像素至 GPU 显存
        m_hasNewFrame = false;                                                          // 复位新帧标志
    }

    glActiveTexture(GL_TEXTURE0);                                                       // 激活显卡 0 号纹理单元
    glBindTexture(GL_TEXTURE_2D, m_textureId);                                          // 将我们的画面纹理绑定到 0 号单元
    m_program.setUniformValue("uTexture", 0);                                           // 告知片元着色器中的 uTexture 从 0 号纹理单元采样

    glBindBuffer(GL_ARRAY_BUFFER, m_vbo);                                               // 绑定存放矩形坐标的 VBO
    glEnableVertexAttribArray(0);                                                       // 启用着色器 location=0 属性 (aPos 顶点位置)
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)0);       // 每个顶点 4 个 float 步长，前 2 个为坐标
    glEnableVertexAttribArray(1);                                                       // 启用着色器 location=1 属性 (aTexCoord 纹理坐标)
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), (void*)(2 * sizeof(float))); // 偏移 2 个 float 后读取后 2 个纹理坐标

    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);                                                // 以三角扇形式绘制 4 个顶点组成矩形画面

    glDisableVertexAttribArray(0);                                                      // 关闭顶点位置属性数组
    glDisableVertexAttribArray(1);                                                      // 关闭纹理坐标属性数组
    m_program.release();                                                                // 解绑着色器程序
}

void GLRenderWidget::renderFrame(const std::vector<uint8_t>& rgbData, int width, int height) {
    m_currentFrameData = rgbData;                                                       // 缓存外部传入的像素数据
    m_videoWidth = width;                                                               // 更新图像宽度
    m_videoHeight = height;                                                             // 更新图像高度
    m_hasNewFrame = true;                                                               // 标记下一次绘制时需要向 GPU 更新纹理
    update();                                                                           // 向 Qt 事件循环请求重绘 (异步触发 paintGL)
}