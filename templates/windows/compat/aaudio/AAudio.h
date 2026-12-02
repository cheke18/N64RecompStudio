// La parte de AAudio que usa audio_hle.cpp, sobre WASAPI (modo compartido, dirigido por eventos): win_platform.cpp
#pragma once
#include <stdint.h>

typedef int32_t aaudio_result_t;
typedef int32_t aaudio_format_t;
typedef int32_t aaudio_performance_mode_t;
typedef int32_t aaudio_data_callback_result_t;
struct AAudioStreamBuilder;
struct AAudioStream;

#define AAUDIO_OK 0
#define AAUDIO_ERROR_UNAVAILABLE (-899)
#define AAUDIO_FORMAT_PCM_I16 1
#define AAUDIO_PERFORMANCE_MODE_LOW_LATENCY 12
#define AAUDIO_CALLBACK_RESULT_CONTINUE 0
#define AAUDIO_CALLBACK_RESULT_STOP 1

typedef aaudio_data_callback_result_t (*AAudioStream_dataCallback)(AAudioStream* stream, void* userData, void* audioData, int32_t numFrames);
typedef void (*AAudioStream_errorCallback)(AAudioStream* stream, void* userData, aaudio_result_t error);

#ifdef __cplusplus
extern "C" {
#endif
aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder** builder);
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder* builder, aaudio_format_t format);
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder* builder, int32_t channels);
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder* builder, int32_t rate);
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder* builder, aaudio_performance_mode_t mode);
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder* builder, AAudioStream_dataCallback callback, void* userData);
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder* builder, AAudioStream_errorCallback callback, void* userData);
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder* builder, AAudioStream** stream);
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder* builder);
aaudio_result_t AAudioStream_requestStart(AAudioStream* stream);
aaudio_result_t AAudioStream_requestPause(AAudioStream* stream);
aaudio_result_t AAudioStream_requestStop(AAudioStream* stream);
aaudio_result_t AAudioStream_close(AAudioStream* stream);
int32_t AAudioStream_getSampleRate(AAudioStream* stream);
const char* AAudio_convertResultToText(aaudio_result_t result);
#ifdef __cplusplus
}
#endif
