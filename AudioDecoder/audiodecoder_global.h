#pragma once
#ifdef AUDIODECODER_EXPORTS
#define AUDIODECODER_API __declspec(dllexport)
#else
#define AUDIODECODER_API __declspec(dllimport)
#pragma comment(lib, "AudioDecoder.lib")
#endif