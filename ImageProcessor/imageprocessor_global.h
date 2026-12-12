#pragma once

#include <QtCore/QObject>

#ifdef IMAGEPROCESSOR_EXPORTS
#define IMAGEPROCESSOR_API Q_DECL_EXPORT
#else
#define IMAGEPROCESSOR_API Q_DECL_IMPORT
#pragma comment(lib, "ImageProcessor.lib")
#endif