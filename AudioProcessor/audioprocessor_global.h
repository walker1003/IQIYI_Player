#pragma once

#include <QtCore/QObject>

#ifdef AUDIOPROCESSOR_EXPORTS
#define AUDIOPROCESSOR_API Q_DECL_EXPORT
#else
#define AUDIOPROCESSOR_API Q_DECL_IMPORT
#pragma comment(lib, "AudioProcessor.lib")
#endif