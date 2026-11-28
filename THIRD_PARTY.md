# Third-party software

GPU Screen Recorder for Windows is GPL-3.0 (see `LICENSE`). It builds on:

| Component | Used for | License | Source |
|---|---|---|---|
| GPU Screen Recorder by dec05eba | The original design: replay buffer, recording, encoder settings (ported, see `PORTING_NOTES.md`) | GPL-3.0 | <https://git.dec05eba.com/gpu-screen-recorder/> |
| FFmpeg 9.1 (`avcodec`, `avformat`, `avutil`, `swresample`), built by `ffmpeg/build_ffmpeg.ps1` | Encoding (NVENC, AMF), audio, muxing. The DLLs ship next to `gsr-win.exe`, a second `avcodec` for older NVIDIA drivers in `legacy\` | LGPL-2.1+ (no GPL or nonfree parts enabled) | <https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz>, git <https://git.ffmpeg.org/ffmpeg.git> (tag `n9.1`) |
| nv-codec-headers n12.0.16.2 and n11.1.5.4 | NVIDIA's NVENC API headers, used to build FFmpeg (not shipped) | MIT | <https://github.com/FFmpeg/nv-codec-headers> |
| AMD AMF headers v1.5.3 | AMD's encoder API headers, used to build FFmpeg (not shipped) | MIT | <https://github.com/GPUOpen-LibrariesAndSDKs/AMF> |
| MSYS2 (2026-11-20 base) | Runs FFmpeg's configure script during the build (not shipped) | Various (GPL tools) | <https://www.msys2.org> |
| Microsoft Edge WebView2 SDK 1.0.4370.26 | The settings window (loader linked statically) | Microsoft WebView2 SDK license (BSD-style) | <https://www.nuget.org/packages/Microsoft.Web.WebView2> |
| Microsoft Xbox Game Bar SDK 7.3.2607010 | The Game Bar widget (its DLL ships inside the widget package) | Microsoft Game Bar SDK license | <https://www.nuget.org/packages/Microsoft.Gaming.XboxGameBar> |
| Inno Setup 6.7.3 | Building the installer (not shipped) | Inno Setup license | <https://jrsoftware.org/isinfo.php> |
| NVIDIA NVENC | Hardware video encoding (part of the NVIDIA driver, reached through FFmpeg) | NVIDIA driver license | |
| AMD AMF | Hardware video encoding (part of the AMD driver, reached through FFmpeg) | AMD driver license | |

None of these are stored in this repository: `setup.ps1` downloads them (with
pinned checksums) into `third_party/`.

The FFmpeg DLLs in the installer are built from the unmodified FFmpeg 9.1
release by `ffmpeg/build_ffmpeg.ps1` and `ffmpeg/build.sh`, which hold the exact
configure options (only the encoders, muxers and libraries the app uses).

"Xbox", "Game Bar", "NVIDIA", "NVENC", "AMD", "Radeon", "AMF" and "ShadowPlay" are trademarks of their
owners. This project isn't affiliated with or endorsed by them.
