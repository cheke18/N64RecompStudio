// Solo los tipos que el motor menciona: en Windows no hay actividad de Android
#pragma once
#include <android/asset_manager.h>
#include <windows.h>

typedef int jint;
typedef int jsize;
struct ANativeWindow { HWND hwnd; };
struct ANativeActivity {
    const char* internalDataPath = "";
    const char* externalDataPath = "";
    AAssetManager* assetManager = nullptr;
    void* vm = nullptr;
    void* clazz = nullptr;
};
struct android_app {
    ANativeActivity* activity = nullptr;
    ANativeWindow* window = nullptr;
    int destroyRequested = 0;
};
