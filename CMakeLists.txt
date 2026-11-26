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
    src/RecompilerEngine.cpp
    src/AndroidExporter.cpp
)

target_include_directories(studio_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

add_executable(N64RecompStudio
    src/main.cpp
    ${IMGUI_SOURCES}
)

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
)

target_link_libraries(N64RecompStudio PRIVATE
    d3d11
    dxgi
    d3dcompiler
)

add_custom_command(TARGET N64RecompStudio POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/templates"
        "$<TARGET_FILE_DIR:N64RecompStudio>/templates"
    COMMENT "Copiando templates a la carpeta del ejecutable"
)

