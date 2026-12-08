# Proyecto de Windows de un juego recompilado. Lo genera N64RecompStudio (exportador "Windows (.exe)"); no hace falta
# nada fuera de Visual Studio / MSVC y CMake: la ventana es Win32, el video WGL (OpenGL 3.3), el audio WASAPI y el mando XInput.
#
#   cmake -S . -B build -A x64 -DGAME_ID=NSME
#   cmake --build build --config Release
cmake_minimum_required(VERSION 3.20)
project(n64recomp_windows C CXX)

if(NOT GAME_ID)
    set(GAME_ID "N64Game")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Runtime estatico: el .exe no necesita el paquete de Visual C++ instalado
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

file(GLOB RECOMP_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/*.c")

set(ENGINE_SOURCES
    src/main.cpp
    src/rcp_hle.cpp
    src/audio_hle.cpp
    src/menu_overlay.cpp
    src/savestate.cpp
    src/guest_sched.cpp
    src/guest_coro.cpp
    src/mips_interp.cpp
    src/rsp_lle.cpp
    src/gameshark.cpp
    src/win_platform.cpp
    src/dualsense_hid.cpp
)

set(RESOURCES "")
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/game.rc")
    set(RESOURCES game.rc)
endif()

set(IMGUI_SOURCES
    src/imgui/imgui.cpp
    src/imgui/imgui_draw.cpp
    src/imgui/imgui_tables.cpp
    src/imgui/imgui_widgets.cpp
    src/imgui/imgui_impl_win32.cpp
    src/imgui/imgui_impl_opengl3.cpp
)

add_executable(game WIN32 ${ENGINE_SOURCES} ${IMGUI_SOURCES} ${RECOMP_SOURCES} ${RESOURCES})
set_target_properties(game PROPERTIES OUTPUT_NAME "${GAME_ID}")

target_include_directories(game PRIVATE src src/imgui src/recomp src/compat)
target_compile_definitions(game PRIVATE N64_WINDOWS=1 NDEBUG _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)

# El motor de C++ recibe lo que Android da por supuesto (POSIX, atributos de clang) con un archivo incluido a la fuerza
target_compile_options(game PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
    $<$<COMPILE_LANGUAGE:CXX>:/O2>
    $<$<COMPILE_LANGUAGE:CXX>:/EHsc>
    $<$<COMPILE_LANGUAGE:CXX>:/wd4244>
    $<$<COMPILE_LANGUAGE:CXX>:/wd4267>
    $<$<COMPILE_LANGUAGE:CXX>:/wd4305>
    $<$<COMPILE_LANGUAGE:CXX>:/wd4996>
    $<$<COMPILE_LANGUAGE:C>:/O1>
    $<$<COMPILE_LANGUAGE:C>:/wd4013>
    $<$<COMPILE_LANGUAGE:C>:/wd4047>
    $<$<COMPILE_LANGUAGE:C>:/wd4024>
    $<$<COMPILE_LANGUAGE:C>:/wd4133>
    $<$<COMPILE_LANGUAGE:C>:/wd4005>
    $<$<COMPILE_LANGUAGE:C>:/wd4244>
    $<$<COMPILE_LANGUAGE:C>:/wd4267>
    $<$<COMPILE_LANGUAGE:C>:/wd4101>
    $<$<COMPILE_LANGUAGE:C>:/wd4102>
    $<$<COMPILE_LANGUAGE:C>:/wd4018>
    $<$<COMPILE_LANGUAGE:C>:/wd4146>
    /MP
    /W1
)

# Las funciones enormes recuperadas (funcs_large*.c, p. ej. 13 MB en Harvest Moon 64) tardan >15 min con /O1: sin optimizar compilan en segundos
file(GLOB LARGE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/recomp/funcs_large*.c")
if(LARGE_SOURCES)
    set_source_files_properties(${LARGE_SOURCES} PROPERTIES COMPILE_OPTIONS "/Od")
endif()

# Solo el motor de C++ lleva el archivo de compatibilidad incluido a la fuerza (el C recompilado ya es portable)
set_source_files_properties(${ENGINE_SOURCES} PROPERTIES COMPILE_OPTIONS "/FIcompat/win_compat.h")

target_link_libraries(game PRIVATE opengl32 gdi32 user32 ole32 windowscodecs winmm)
