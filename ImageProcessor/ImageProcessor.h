#pragma once
#include <QString>
#include <vector>
#include <cstdint>
#include "imageprocessor_global.h"

// 封装解码后传给 OpenGL 的帧数据结构
struct IMAGEPROCESSOR_API ImageFrame {
    std::vector<uint8_t> rgbData;
    int width = 0;
    int height = 0;
    bool isValid = false;
};

class IMAGEPROCESSOR_API ImageProcessor {
public:
    ImageProcessor() = default;
    ~ImageProcessor() = default;

    // 输入路径，输出 RGB 像素
    static ImageFrame decode(const QString& filePath);
};