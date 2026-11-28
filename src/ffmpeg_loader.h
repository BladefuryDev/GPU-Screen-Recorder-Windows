// Picks which libavcodec gsr-win runs with, before FFmpeg is first used.
//
// FFmpeg's NVENC encoders only start on a driver at least as new as the NVIDIA
// headers they were built with. The main build (ffmpeg\build_ffmpeg.ps1) uses
// headers that need driver 522.25+ (GTX 750 and newer, AV1 on RTX 40+). Older
// drivers - the GTX 600 / 700 (Kepler) cards end at 474 - get
// legacy\avcodec-63.dll, built with headers that need 471.41+.
//
// avcodec and avformat are delay-loaded (CMakeLists.txt), so loading the legacy
// DLL first by its full path makes every later use resolve to it.
#pragma once

#include <cstdint>
#include <string>

namespace gsr {

// The newest NVENC API the installed NVIDIA driver offers, as (major << 4) | minor
// (0xC1 = 12.1), or 0 without an NVIDIA driver.
uint32_t nvenc_driver_api();

// Loads the legacy avcodec when the driver needs it. Call once at startup,
// before any libavcodec / libavformat function. Logs what it chose.
void prepare_ffmpeg();

} // namespace gsr
