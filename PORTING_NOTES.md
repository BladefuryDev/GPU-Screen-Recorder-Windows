# GPU Screen Recorder for Windows: porting notes

Upstream: GPU Screen Recorder by dec05eba (GPL-3.0), snapshot r1550.f97d1e3,
plus GPU Screen Recorder UI r784.69a8aee for the ShadowPlay-style defaults.
Sources: <https://git.dec05eba.com/gpu-screen-recorder/> and
<https://git.dec05eba.com/gpu-screen-recorder-ui/> (snapshots of those
revisions are at `https://dec05eba.com/snapshot/`, as pinned in the Flathub
recipe com.dec05eba.gpu_screen_recorder).

## What carried over and what was rewritten

Upstream is about 39k lines of C, and most of it is the Linux platform layer:
KMS, X11, Wayland, PipeWire, EGL, VAAPI, CUDA-GL interop, D-Bus. None of that
exists on Windows. The part that defines how the program behaves is small and
platform-free, and that part is ported closely:

| Upstream file | Windows file | How close |
|---|---|---|
| `src/replay_buffer/replay_buffer_ram.c` | `src/packet_router.cpp` (ReplayBuffer) | Same idea: encoded packets in RAM, wall-clock stamped. Pruned by time instead of a fixed packet count. |
| `src/replay_buffer/replay_buffer_disk.c` | `src/packet_router.cpp` (ReplaySegment) | Same design: index in RAM, data in 256 MB segment files dropped as they age out. Segments are opened delete-on-close, so Windows removes them even after a crash. `[replay] storage = disk`. |
| `src/encoder/encoder.c` | `src/packet_router.cpp` | Same routing: every packet goes to the replay buffer and to each active recording, recordings start at the next video keyframe. |
| `src/recorder/replay_save.c` | `src/replay_save.cpp` | Same algorithm: clone buffer, binary-search the start time, seek forward to a video keyframe, rebase timestamps, write on a worker thread. |
| `src/recorder/muxer.c` | `src/muxer.cpp` | Same: streams from codec contexts, `hybrid_fragmented` mp4 for recordings. |
| `src/recorder/video_codec.c` (NVIDIA path) | `src/video_encoder.cpp` | Same quality table (qp 35/30/25/22), gop = fps x keyint (2 s), no B-frames, tune ll, forced-idr, BT.709 limited. |
| `src/recorder/video_codec.c` (VAAPI path, AMD) | `src/video_encoder.cpp` (`set_amf_options`) | AMD runs on AMF instead of VAAPI: same quality table (AV1 qp x4), cqp/cbr, forced IDR, no B-frames. |
| `src/recorder/codec_select.c` | `src/recorder.cpp`, `src/video_encoder.cpp` | Encoder family picked by the GPU vendor of the recorded monitor's adapter (NVIDIA -> NVENC, AMD -> AMF), like upstream picks NVENC or VAAPI. |
| `src/recorder/recorder.c` frame loop | `src/recorder.cpp` | Same constant-frame-rate clock: frames counted against a monotonic clock, missed ticks re-send the last frame. |
| `src/recorder/audio_capture.c` | `src/audio_capture.cpp` | Same goal (audio locked to the video clock, silence filled in), different mechanism, see below. |
| GSR-UI `Config.cpp` defaults | `src/config.cpp` | Same hotkeys: Alt+F10 save, Alt+Shift+F10 replay on/off, Alt+F9 record, Alt+F11 last minute, Alt+F12 last 10 minutes. |

## The Windows platform layer (new code)

- **Capture: DXGI Desktop Duplication** (`src/capture.cpp`). Lowest-overhead
  monitor capture on Windows; frames arrive as D3D11 textures and never leave
  the GPU. Works on any monitor and on borderless/flip-model fullscreen games.
  The cursor comes separately from DXGI and is drawn onto the frame with a tiny
  shader (colour, masked-colour and monochrome cursors; XOR parts invert).
  "focused" mode records the monitor the foreground window is on and, with
  `follow_focus`, switches monitors mid-session when the game moves.
- **Colour conversion: D3D11 Video Processor** (`src/color_convert.cpp`).
  BGRA -> NV12 BT.709 limited on the GPU's fixed-function video engine, written
  straight into FFmpeg's D3D11 frame textures. It also scales (output
  resolution option, or a second monitor with a different size) and letterboxes.
  Replaces upstream's GLSL colour-conversion shaders.
- **Encode: FFmpeg `h264_nvenc` / `hevc_nvenc` / `av1_nvenc` (NVIDIA) or
  `h264_amf` / `hevc_amf` / `av1_amf` (AMD) on a D3D11VA device that wraps the
  capture device.** Zero-copy: capture texture -> video processor -> encoder.
  Replaces upstream's CUDA/GL interop and VAAPI.
- **FFmpeg is built for the project** (`ffmpeg/build_ffmpeg.ps1`): only the
  pieces the app uses (about 3 MB instead of ~100 MB), LGPL, static C runtime.
  Two builds from one source: NVIDIA headers n12.0 (driver 522.25+, AV1) and
  n11.1 (driver 471.41+, GTX 600/700). `src/ffmpeg_loader.cpp` asks the driver
  which NVENC API it has and loads `legacy\avcodec-63.dll` first when needed;
  avcodec/avformat are delay-loaded so that choice comes before any use.
- **Audio: WASAPI** loopback (`default_output`) and capture (`default_input`,
  or a device by name). Each source fills a jitter buffer; each track runs on
  the recording clock, pulls one AAC frame at a time from its sources, mixes
  them (upstream's `amix`), and fills silence when a source has nothing (WASAPI
  loopback sends nothing at all while the PC is silent). A source that ran dry
  waits until its buffer is primed again before it plays, so audio coming back
  after silence doesn't crackle. Default device changes (headphones) are
  followed automatically.
- **Status indicator** (`src/overlay.cpp`), ShadowPlay's corner icon rather than
  anything upstream has: a layered, click-through, never-activated topmost
  window drawn with UpdateLayeredWindow, on the monitor being captured.
  `SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE)` keeps it out of Desktop
  Duplication, so it isn't in the videos it reports on. A 1 s timer follows
  monitor switches and DPI changes and re-asserts topmost.
- **Control: tray icon + RegisterHotKey + single-instance IPC.** Replaces
  upstream's signals (SIGUSR1 = save replay, etc.). `gsr-win.exe --save-replay`
  sent from a second process does the same thing as the hotkey, so Stream Deck
  style tools can drive it.
- **Startup at sign-in.** The autostart runs while Explorer, drivers and audio
  devices are still settling, so nothing there is allowed to fail for good:
  Instant Replay retries (5 s for a minute, then 30 s) when the session can't
  start or stops on an error, the tray icon is re-added until Explorer takes it,
  and the previous launch's log is kept as `gsr-previous.log`.

- **Per-app audio: process loopback** (`src/app_audio.cpp`, Windows 10 2004+).
  `app:Discord.exe` records only that program's process tree;
  `desktop_except:Discord.exe` records everything except it (Windows allows one
  excluded tree per stream). Follows the app across restarts. The tray's
  *Audio tracks* menu writes the `trackN` lines in config.ini. This is
  ShadowPlay's per-device tracks plus upstream's PipeWire app audio.
- **Clock drift correction.** Each source's buffer is held at 50 ms by a PI
  controller that reads up to 0.5% faster or slower (linear interpolation).
  Measured during development: a USB microphone running +397 ppm, which
  uncorrected is ~24 ms of A/V drift per minute.

- **Game Bar.** `widget/` is an Xbox Game Bar widget (UWP, C++/WinRT, code-built
  UI, packaged by hand with makeappx). Lessons from building it without VS:
  - XAML needs `init_apartment(multi_threaded)` before `Application::Start`
    (single-threaded or none fails with RPC_E_WRONG_THREAD-style 0x8001010E).
  - The manifest must register the SDK's 16 runtime classes as an
    inProcessServer (VS generates this from the winmd's Implementation dll),
    declare `Microsoft.VCLibs.140.00` (the SDK dll imports MSVCP140_APP), and
    ship `Microsoft.Gaming.XboxGameBar.Private.winmd` next to the public one.
  - The SDK readme's proxy-stub list has errors: IXboxGameBarWidgetNotificationHost
    carries IXboxGameBarWidgetHost10's IID (Windows rejects the package), and
    IXboxGameBarActivityHost is really IXboxGameBarWidgetActivityHost.
    `make_proxystub.py` takes the names from the readme and the IIDs from the
    private winmd.
  - Compile with `/utf-8` or the Segoe MDL2 icon glyphs turn into tofu.
- **Game Bar shortcuts.** Windows keeps Win+Alt+G/R registered for Game Bar
  even with its capture off; a low-level keyboard hook answers them first.

## Deliberate differences from upstream

- Replay and manual recording share one encoder session (upstream's `-ro`
  feature), so ShadowPlay's "Instant Replay on + record a session" works.
- Audio offsets on replay save are computed by rescaling the video keyframe's
  timestamp into the audio time base, instead of taking the first audio packet
  after the keyframe. Exact sync instead of up to one audio frame off.
- `vbr` mode uses NVENC's own constant-quality target (`cq`) rather than
  upstream's qmin/qmax trick. On AMD it is constant QP: AMF's quality-VBR level
  has no documented scale.
- Recordings are written by a writer thread per file, so a slow disk can't stall
  capture. Upstream writes from the capture thread.
- Default audio codec is AAC (upstream: Opus), for Windows editors and players.

## Not ported (Linux-only or out of scope for v1)

KMS/X11/Wayland/portal capture, NvFBC, VAAPI/Vulkan encoders, live streaming (rtmp/srt/whip), screenshots, plugins, HDR capture,
the Alt+Z overlay, pause.

## Known limits

- NVIDIA (NVENC) and AMD (AMF). The AMD path and the legacy (Kepler) build are
  written to the same pattern as the tested NVIDIA path but haven't run on that
  hardware yet. Intel (Quick Sync) isn't wired up: it needs a QSV device derived
  from the D3D11 one and libvpl in the FFmpeg build.
- The monitor must be driven by the GPU that encodes (same adapter for capture
  and encode); no cross-adapter copy for Optimus laptops yet.
- True exclusive-fullscreen (old DX9-style) games may show black frames or force
  a duplication reset; borderless and modern flip-model fullscreen are fine.
- Rotated (portrait) monitors: the picture is rotated correctly, the cursor
  position is not corrected yet.
