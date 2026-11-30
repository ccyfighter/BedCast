cmake_minimum_required(VERSION 3.20)
project(BedCast LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(BedCast WIN32
    src/main.cpp
    src/screen_capture.cpp
    src/h264_encoder.cpp
    src/audio_capture.cpp
)

target_compile_definitions(BedCast PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

if(MSVC)
    target_compile_options(BedCast PRIVATE /utf-8)
endif()

target_link_libraries(BedCast PRIVATE
    d3d11
    dxgi
    mfplat
    mf
    mfuuid
    wmcodecdspuuid
    ole32
    oleaut32
    uuid
    ws2_32
    avrt
    shell32
    user32
    gdi32
)
