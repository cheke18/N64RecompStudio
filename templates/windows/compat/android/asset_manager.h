// Los "assets" del puerto de Windows son la carpeta assets/ junto al .exe
#pragma once
#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif
struct AAssetManager;
struct AAsset;
struct AAssetDir;
enum { AASSET_MODE_UNKNOWN = 0, AASSET_MODE_RANDOM = 1, AASSET_MODE_STREAMING = 2, AASSET_MODE_BUFFER = 3 };

AAsset* AAssetManager_open(AAssetManager* manager, const char* name, int mode);
const void* AAsset_getBuffer(AAsset* asset);
long AAsset_getLength(AAsset* asset);
void AAsset_close(AAsset* asset);
AAssetDir* AAssetManager_openDir(AAssetManager* manager, const char* name);
const char* AAssetDir_getNextFileName(AAssetDir* dir);
void AAssetDir_close(AAssetDir* dir);
#ifdef __cplusplus
}
#endif
