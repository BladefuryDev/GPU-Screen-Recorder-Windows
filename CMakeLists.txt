cmake_minimum_required(VERSION 3.20)
project(gsr_windows LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# Static C++ runtime: no Visual C++ redistributable needed on the target PC.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(WEBVIEW2_DIR "${CMAKE_SOURCE_DIR}/third_party/webview2/pkg/build/native" CACHE PATH "WebView2 SDK (NuGet build/native)")
set(FFMPEG_DIR "${CMAKE_SOURCE_DIR}/third_party/ffmpeg" CACHE PATH "FFmpeg shared build from ffmpeg/build_ffmpeg.ps1 (include/, lib/, bin/, bin/legacy/)")

add_executable(gsr-win WIN32
    src/main.cpp
    src/util.cpp
    src/config.cpp
    src/capture.cpp
    src/color_convert.cpp
    src/video_encoder.cpp
    src/audio_capture.cpp
    src/app_audio.cpp
    src/muxer.cpp
    src/packet_router.cpp
    src/recorder.cpp
    src/settings_window.cpp
    src/updater.cpp
    src/ffmpeg_loader.cpp
    src/overlay.cpp
    src/gsr-win.rc
)

target_include_directories(gsr-win PRIVATE "${FFMPEG_DIR}/include" "${WEBVIEW2_DIR}/include")
target_link_directories(gsr-win PRIVATE "${FFMPEG_DIR}/lib" "${WEBVIEW2_DIR}/x64")
target_link_libraries(gsr-win PRIVATE
    avcodec avformat avutil swresample delayimp WebView2LoaderStatic dwmapi
    d3d11 dxgi d3dcompiler ole32 avrt winmm shlwapi shell32 version user32 gdi32 advapi32)
target_compile_definitions(gsr-win PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
target_compile_options(gsr-win PRIVATE /utf-8 /W3 /permissive- /Zc:__cplusplus)
# The manifest comes from gsr-win.rc (DPI awareness).
target_link_options(gsr-win PRIVATE /MANIFEST:NO)
# avcodec (and avformat, which imports it) load on first use, so ffmpeg_loader.cpp
# can pick the legacy avcodec for old NVIDIA drivers first.
target_link_options(gsr-win PRIVATE /DELAYLOAD:avcodec-63.dll /DELAYLOAD:avformat-63.dll)

# FFmpeg DLLs next to the exe, the legacy avcodec in legacy\.
foreach(dll avcodec-63 avformat-63 avutil-61 swresample-7)
    add_custom_command(TARGET gsr-win POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${FFMPEG_DIR}/bin/${dll}.dll" "$<TARGET_FILE_DIR:gsr-win>")
endforeach()
add_custom_command(TARGET gsr-win POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:gsr-win>/legacy"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${FFMPEG_DIR}/bin/legacy/avcodec-63.dll" "$<TARGET_FILE_DIR:gsr-win>/legacy")

# The settings page and manifest are compiled into the exe through the .rc file.
set_source_files_properties(src/gsr-win.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_SOURCE_DIR}/src/settings.html;${CMAKE_SOURCE_DIR}/src/gsr-win.manifest;${CMAKE_SOURCE_DIR}/src/gsr-win.ico")
