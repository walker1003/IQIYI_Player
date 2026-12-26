#pragma once

#include <QtCore/QObject>

#ifdef MEDIAPROCESSOR_EXPORTS
#define MEDIAPROCESSOR_API Q_DECL_EXPORT
#else
#define MEDIAPROCESSOR_API Q_DECL_IMPORT
#pragma comment(lib, "MediaProcessor.lib")
#endif