#pragma once

#include <QtCore/QObject>

#if defined(NDIMANAGER_EXPORTS)
#define NDIMANAGER_API Q_DECL_EXPORT
#else
#define NDIMANAGER_API Q_DECL_IMPORT
#pragma comment(lib, "NDIManager.lib")
#endif