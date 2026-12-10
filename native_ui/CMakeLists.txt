cmake_minimum_required(VERSION 3.20)
project(aiden_hud LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(aiden-hud WIN32
    src/main.cpp
    src/desktop_capture.cpp
    src/warp_overlay.cpp
    src/capture_fx_overlay.cpp
    src/ws_client.cpp
    src/icon_cache.cpp
    src/image_loader.cpp
    src/markdown_renderer.cpp
    src/a2ui_renderer.cpp
    src/cards_renderer.cpp
    src/pill_renderer.cpp
)

target_include_directories(aiden-hud PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(aiden-hud PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)

if(MSVC)
    target_compile_options(aiden-hud PRIVATE /W3 /EHsc /utf-8 /O2)
endif()

target_link_libraries(aiden-hud PRIVATE
    d3d11
    dxgi
    d3dcompiler
    dcomp
    d2d1
    dwrite
    windowscodecs
    winhttp
    dwmapi
    shcore
    user32
    gdi32
    ole32
    shell32
)
