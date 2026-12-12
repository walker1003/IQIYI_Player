#pragma once

#include <QtCore/QObject>

#ifdef VIDEOPROCESSOR_EXPORTS
#define VIDEOPROCESSOR_API Q_DECL_EXPORT
#else
#define VIDEOPROCESSOR_API Q_DECL_IMPORT
#pragma comment(lib, "VideoProcessor.lib")
#endif