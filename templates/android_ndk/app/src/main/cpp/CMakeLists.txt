set_property(GLOBAL PROPERTY JOB_POOLS compile=3 link=1)
set(CMAKE_JOB_POOL_COMPILE compile)
set(CMAKE_JOB_POOL_LINK link)
set(ENV{CMAKE_BUILD_PARALLEL_LEVEL} "4")
add_compile_options(-O1 -g0)
# Los asserts del codigo recompilado (p. ej. NAN_CHECK) abortarian donde la consola sigue adelante
add_compile_definitions(NDEBUG)
cmake_minimum_required(VERSION 3.22.1)
project(n64recomp_port C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

file(GLOB RECOMP_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/recomp/*.c")

add_library(n64recomp_port SHARED
    main.cpp
    rcp_hle.cpp
    audio_hle.cpp
    menu_overlay.cpp
    savestate.cpp
    guest_sched.cpp
    mips_interp.cpp
    rsp_lle.cpp
    gameshark.cpp
    ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c
    ${RECOMP_SOURCES}
)

# Los emuladores (RSP y MIPS) y la mezcla de audio se compilan optimizados: con -O1 el emulador del RSP gastaba
# media CPU en Resident Evil 2 y su audio llegaba tarde
set_source_files_properties(rsp_lle.cpp mips_interp.cpp audio_hle.cpp PROPERTIES COMPILE_OPTIONS "-O3")

target_compile_options(n64recomp_port PRIVATE
    -Wno-unused-variable
    -Wno-unused-label
    -Wno-parentheses-equality
    -Wno-implicit-function-declaration
    -Wno-int-conversion
    -Wno-macro-redefined
    -Wno-pointer-sign
)

target_include_directories(n64recomp_port PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/recomp
    ${ANDROID_NDK}/sources/android/native_app_glue
)

# Segmentos alineados a 16 KB: Android 15+ con paginas de ese tamano avisa o no carga la biblioteca sin esto
target_link_options(n64recomp_port PRIVATE "-Wl,-z,max-page-size=16384")

target_link_libraries(n64recomp_port
    android
    log
    EGL
    GLESv3
    aaudio
)



