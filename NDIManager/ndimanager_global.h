#if defined(NDIMANAGER_EXPORTS) || defined(NDIMANAGER_LIB)
#define NDIMANAGER_API __declspec(dllexport)
#else
#define NDIMANAGER_API __declspec(dllimport)
#pragma comment(lib, "NDIManager.lib")
#endif