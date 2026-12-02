// opendir / readdir / closedir sobre la API de Windows
#pragma once
#include <windows.h>
#include <string.h>
#include <stdlib.h>

struct dirent { char d_name[MAX_PATH]; };
struct DIR { HANDLE handle; WIN32_FIND_DATAA data; bool first; dirent entry; };

static inline DIR* opendir(const char* path) {
    char pattern[MAX_PATH + 4];
    strncpy(pattern, path, MAX_PATH);
    pattern[MAX_PATH - 1] = 0;
    strcat(pattern, "\\*");
    DIR* dir = new DIR();
    dir->handle = FindFirstFileA(pattern, &dir->data);
    if (dir->handle == INVALID_HANDLE_VALUE) { delete dir; return nullptr; }
    dir->first = true;
    return dir;
}
static inline dirent* readdir(DIR* dir) {
    if (dir->first) dir->first = false;
    else if (!FindNextFileA(dir->handle, &dir->data)) return nullptr;
    strncpy(dir->entry.d_name, dir->data.cFileName, MAX_PATH - 1);
    dir->entry.d_name[MAX_PATH - 1] = 0;
    return &dir->entry;
}
static inline int closedir(DIR* dir) { FindClose(dir->handle); delete dir; return 0; }
