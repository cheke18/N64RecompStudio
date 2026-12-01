cmake_minimum_required(VERSION 3.20)
project(N64RecompStudio C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(IMGUI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui")

set(IMGUI_SOURCES
    "${IMGUI_DIR}/imgui.cpp"
    "${IMGUI_DIR}/imgui_demo.cpp"
    "${IMGUI_DIR}/imgui_draw.cpp"
    "${IMGUI_DIR}/imgui_tables.cpp"
    "${IMGUI_DIR}/imgui_widgets.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_win32.cpp"
    "${IMGUI_DIR}/backends/imgui_impl_dx11.cpp"
)

add_library(studio_core STATIC
    src/RomAnalyzer.cpp
    src/BootEmulator.cpp
    src/RecompilerEngine.cpp
    src/AndroidExporter.cpp
    src/RomPatcher.cpp
    src/ToolchainCheck.cpp
    # El lector de trucos del runtime: el programa lista exactamente lo que ofrecera el APK
    templates/android_ndk/app/src/main/cpp/gameshark.cpp
)

target_include_directories(studio_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

add_executable(N64RecompStudio
    src/main.cpp
    src/GameSummary.cpp
    src/Localization.cpp
    src/StudioLogo.cpp
    src/app.rc
    ${IMGUI_SOURCES}
)

# El compilador de recursos no sigue estas dependencias por si solo
set_source_files_properties(src/app.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/app.ico;${CMAKE_CURRENT_SOURCE_DIR}/assets/studio_logo.png")

target_include_directories(N64RecompStudio PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${IMGUI_DIR}"
    "${IMGUI_DIR}/backends"
)

target_link_libraries(N64RecompStudio PRIVATE
    studio_core
    d3d11
    dxgi
    d3dcompiler
    comdlg32
    shell32
    ole32
    windowscodecs
)

target_link_libraries(N64RecompStudio PRIVATE
    d3d11
    dxgi
    d3dcompiler
)

# Las mismas etapas sin ventana, para compilar el catalogo por lotes (scripts/compilar_catalogo.py)
add_executable(N64RecompCli src/cli.cpp)
target_link_libraries(N64RecompCli PRIVATE studio_core shell32)

# Los textos de la interfaz (incluidos los pasos de las tareas del motor) van en UTF-8, que es lo que espera ImGui
if(MSVC)
    target_compile_options(studio_core PRIVATE /utf-8)
    target_compile_options(N64RecompStudio PRIVATE /utf-8)
    target_compile_options(N64RecompCli PRIVATE /utf-8)
endif()

add_custom_command(TARGET N64RecompStudio POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/templates"
        "$<TARGET_FILE_DIR:N64RecompStudio>/templates"
    COMMENT "Copiando templates a la carpeta del ejecutable"
)

