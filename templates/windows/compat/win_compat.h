// Se incluye a la fuerza (/FI) en todos los archivos C++ del puerto de Windows: lo que el motor de Android da por
// supuesto de POSIX / clang y MSVC no trae.
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <windows.h>
// windows.h define macros con nombres que el motor usa para sus propias estructuras
#ifdef DrawState
#undef DrawState
#endif
#ifdef GetObject
#undef GetObject
#endif
#include <io.h>
#include <direct.h>
#include <process.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <stdint.h>
#include <stdlib.h>

#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif
#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#define mkdir(path, mode) _mkdir(path)
#define __builtin_expect(expr, hint) (expr)
#define __attribute__(x)
#define __builtin_unreachable() __assume(0)
typedef intptr_t ssize_t;

#include <intrin.h>
#include <time.h>
#include <stdio.h>
static inline int n64_clz(uint32_t v) { unsigned long index; return _BitScanReverse(&index, v) ? 31 - (int)index : 32; }
#define __builtin_clz(x) n64_clz((uint32_t)(x))
#define fsync(fd) _commit(fd)
#define fileno _fileno
#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 1
static inline int clock_gettime(int, struct timespec* ts) {
    LARGE_INTEGER freq, now;
    QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&now);
    ts->tv_sec = (time_t)(now.QuadPart / freq.QuadPart);
    ts->tv_nsec = (long)((now.QuadPart % freq.QuadPart) * 1000000000ll / freq.QuadPart);
    return 0;
}
#endif

#define localtime_r(t, result) (localtime_s((result), (t)) == 0 ? (result) : nullptr)
static inline void usleep(unsigned long microseconds) { Sleep((DWORD)((microseconds + 999) / 1000)); }

// Los registros de arrancada del puerto: logica comun a todo el motor (ver win_platform.cpp)
#define N64_WINDOWS 1
