#pragma once

#include <vector>
#include <cstdint>
#include <QString>
#include "imageprocessor_global.h"

struct ImageFrame {                                             // 纯数据帧结构体，完全不依赖 FFmpeg 头文件
    std::vector<unsigned char> data;                            // RGBA 像素数据缓冲区 (每像素 4 字节)
    int width = 0;                                              // 图像宽度
    int height = 0;                                             // 图像高度
    bool valid = false;                                         // 解码结果是否有效
};

class IMAGEPROCESSOR_API ImageProcessor {
public:
    ImageProcessor() = default;                                 // 默认构造函数
    ~ImageProcessor() = default;                                // 默认析构函数

    static ImageFrame decode(const QString& filePath);          // 静态解码接口：输入路径，返回 RGBA 图像帧
};