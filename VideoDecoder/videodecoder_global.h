#pragma once
#ifdef VIDEODECODER_EXPORTS
#define VIDEODECODER_API __declspec(dllexport)
#else
#define VIDEODECODER_API __declspec(dllimport)
#pragma comment(lib, "VideoDecoder.lib")
#endif