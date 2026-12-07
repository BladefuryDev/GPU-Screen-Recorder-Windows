# GPU Screen Recorder for Windows

A Windows port of [GPU Screen Recorder](https://git.dec05eba.com/gpu-screen-recorder/)
by dec05eba: ShadowPlay-style Instant Replay and recording, done entirely on the
GPU, on any monitor, from a small tray app.

- **Instant Replay**: the last N minutes (default 5) stay in RAM as encoded
  video. Press **Alt+F10** and they're written to disk. Short on memory? Settings >
  Instant Replay > *Keep the buffer in: Disk* keeps it in self-cleaning files
  instead, with only a few MB of RAM used.
- **Recording**: **Alt+F9** starts/stops a normal recording. It runs alongside
  Instant Replay on the same encoder, so there's no extra cost.
- **Any monitor**: records the monitor your game is on and follows it if you
  move to another screen (or pin it to one monitor in the settings).
- **On-screen indicator**, ShadowPlay style: a small ring in a corner of the
  recorded screen while Instant Replay runs, the ring with the green dot while
  recording, nothing when neither runs. Corner and distance in Settings >
  General. It's click-through and never shows up in your videos (it can't
  appear over old exclusive-fullscreen games; borderless is fine).
- **Per-game folders**: `Videos\GPU Screen Recorder\<Game>\Replay_2026-11-27_20-15-03.mp4`.
- **GPU only**: Desktop Duplication -> D3D11 video processor -> NVENC (NVIDIA)
  or AMF (AMD). The frames never touch the CPU.
- **Audio tracks per device or per app**: tray menu > *Audio tracks*, tick
  what gets its own track: desktop audio, your mic, any output/input device,
  or a single program (Discord, the game, a browser). *Leave X out of Desktop
  audio* stops an isolated app from also landing on the desktop track. A mix of
  everything goes in as track 1 for players that only play one track; editors
  see every track by name. Follows the Windows default device, and holds A/V
  sync over long sessions (device clock drift is corrected).

## Install

Download `GPU-Screen-Recorder-Setup-<version>.exe` from
[Releases](https://github.com/BladefuryDev/GPU-Screen-Recorder-Windows/releases/latest)
and run it. It asks for administrator once and offers: a desktop shortcut, Start with Windows, the Xbox Game Bar
widget (Windows 11), and turning off Game Bar's own background recording.
Start menu: *GPU Screen Recorder*, *GPU Screen Recorder Settings*, *Uninstall*.

**Updating**: the app checks for a new release when it starts and asks once
(Settings > General can turn that off, or *Check now*). The prompt lists what
changed since your version (commit lines, changed files); *See changes* opens
Settings > General > Updates with each file's diff folded away. Saying yes installs it
silently: Windows asks for permission, the app restarts on the new version,
and nothing else changes. It won't ask again until its next launch.
Doing it by hand works too: run the newer installer over the old one. It says "update from
X to Y", keeps your folder, settings and earlier choices, skips the terms,
closes the running app, and updates the Game Bar widget in place if you have it
(whether it came from the installer or from Settings). Installing an older
version over a newer one asks first.

Uninstall from Settings > Apps (or the Start menu). It closes the app, removes
the widget and the app's registry entries, and asks whether to delete your
settings. Videos are never touched.

## Hotkeys (same as GPU Screen Recorder UI)

| Keys | Action |
|---|---|
| Alt+F10 | Save replay (full length) |
| Alt+F11 | Save the last minute |
| Alt+F12 | Save the last 10 minutes |
| Alt+Shift+F10 | Instant Replay on/off |
| Alt+F9 | Start/stop recording |

It also answers Windows Game Bar's capture shortcuts in Game Bar's place:
**Win+Alt+G** saves a replay, **Win+Alt+R** starts/stops recording (Win+G still
opens the overlay). Turn off with `gamebar_shortcuts = false`. These go
through a keyboard hook, so like AutoHotkey they don't fire while a program
running as administrator has focus; the Alt+F keys always work.

### Game Bar widget

Press **Win+G**: the *GPU Screen Recorder* widget shows whether Instant Replay
or a recording is running (with the recording time) and has Save replay,
Last minute, Record/Stop and an Instant Replay switch. If the tray app isn't
running it offers a Start button. Pin it to keep it on screen in games.

It lives in `widget/`: C++/WinRT with the UI built in code, so it builds with
the normal C++ tools (no Visual Studio UWP workload) against Microsoft's Game
Bar SDK 7.3.2607010 (in `third_party/xboxgamebar`).

```
powershell -ExecutionPolicy Bypass -File widget\build_widget.ps1 -Version 0.2.0.0
powershell -ExecutionPolicy Bypass -File widget\install_widget.ps1
```

The package is unsigned (a Windows 11 feature), so installing or updating it
asks for administrator once each time. `install_widget.ps1 -Remove` uninstalls.
The widget is sandboxed, so it talks to the tray app through files in its own
data folder (`status.ini` from the app, `command.txt` from the widget). The
tray app also registers `gsrwin:` links (`gsrwin:save-replay`,
`gsrwin:toggle-record`, ...) so the widget can start it.

### Windows' own recording

Windows' own background recording ("Record what happened", Game DVR) can keep
its own replay running alongside, costing performance. The installer's *Turn
off Game Bar's own background recording* option switches it off with three
per-user registry values: `HKCU\System\GameConfigStore\GameDVR_Enabled = 0`,
and under `HKCU\Software\Microsoft\Windows\CurrentVersion\GameDVR`,
`AppCaptureEnabled = 0` and `HistoricalCaptureEnabled = 0`. Turn it back on
in Windows Settings > Gaming > Captures.

If a hotkey is reported as taken, `tools\hotkey_owner\x64\hotkey_owner.exe Alt+F12`
names the program that owns it (it presses the key once while watching who
receives it; run it as administrator if the owner runs elevated, and use the
`x86` build for 32-bit owners). Known clash: Razer Cortex holds Alt+F12 for a
hidden log window and can't be told otherwise; if you use Cortex, move "save
last 10 minutes" to e.g. Alt+Shift+F12 in Settings > Hotkeys.

The NVIDIA app (GeForce Experience / NVIDIA App overlay) uses Alt+F10 and
Alt+F9 too. Turn off its Instant Replay and its shortcuts, or change the keys
here. The app tells you when a hotkey is already taken.

## Use

Start *GPU Screen Recorder* (desktop or Start menu): it opens Settings, and a
dot appears in the tray: grey = idle, **green ring = Instant Replay on**,
**red = recording**. Closing Settings leaves it running in the tray. Starting
it again while it runs just brings Settings back. With *Start with Windows* it
starts quietly in the tray (`gsr-win.exe --tray`).

Click the tray icon for Settings, right-click it for the menu (save replay,
record, audio tracks, videos folder, ...).

Settings pages: Instant Replay (length, with the RAM it will use), Video quality, Capture,
Audio tracks, Hotkeys (click and press the keys) and General. Save applies at
once; only capture/video/audio changes restart the session (which clears the
replay buffer), and during a recording they wait until it stops. The window is
a WebView2 page (`src/settings.html`, compiled into the exe).

Everything is stored in `%APPDATA%\GSR-Windows\config.ini`, with each option
explained; **Edit config file** opens it directly. The log is next to it (`gsr.log`),
and the launch before keeps its log as `gsr-previous.log` (tray menu: **Open
previous launch's log**).

If Instant Replay can't start (right after sign-in the display or audio may not
be ready yet) or stops on an error, it tries again by itself: every 5 seconds for
a minute, then every 30 seconds, until it runs or you turn it off. The tray icon's
tooltip says "waiting to start" meanwhile.

Other programs can drive it too, the way upstream used signals:

```
gsr-win.exe --save-replay        gsr-win.exe --toggle-record
gsr-win.exe --save-replay-1min   gsr-win.exe --toggle-replay
gsr-win.exe --save-replay-10min  gsr-win.exe --quit
```

## Build

Needs Windows 10/11 x64, Visual Studio 2022 Build Tools (C++ workload, which
includes CMake, Ninja and the Windows SDK), and Python 3 with Pillow (icons).
Everything else is fetched by `setup.ps1` into `third_party/` (not kept in
git): the WebView2 SDK, the Xbox Game Bar SDK, a portable Inno Setup 6.7, and
FFmpeg 9.1, which it builds from source with `ffmpeg/build_ffmpeg.ps1` (a few
minutes; it uses MSYS2 from `C:\msys64` or fetches a portable copy, and removes
its work folder afterwards). Downloads are checked against pinned checksums;
see `THIRD_PARTY.md` for versions, licenses and sources.

```
powershell -ExecutionPolicy Bypass -File setup.ps1
powershell -ExecutionPolicy Bypass -File build_all.ps1
```

The version number lives in `src/version.h` only; the exe, the widget package,
the Settings page and the installer all take it from there.

builds the app (`build.ps1`), the Game Bar widget (`widget\build_widget.ps1`),
the hotkey tool (`tools\hotkey_owner\build.ps1`) and the installer
(`installer\gsr-win.iss`) into `dist\`. Each step's script also runs alone.

Folders: `src/` app, `widget/` Game Bar widget, `installer/` setup script and
terms, `tools/` helpers. The original Linux sources are at
<https://git.dec05eba.com/gpu-screen-recorder/>; `PORTING_NOTES.md` maps them
to the files here.

## Requirements

- **Windows 11, or Windows 10 (1703 or later)**, 64-bit. The Game Bar widget
  needs Windows 11. Per-app audio tracks use process loopback, which Windows 10
  only has in late builds (tested on Windows 11). The Settings window uses the
  WebView2 runtime, built into Windows 11 and installed with Edge on Windows 10.
- **An NVIDIA or AMD GPU with a hardware video encoder:**

  | GPU | Driver | H.264 | HEVC | AV1 |
  |---|---|---|---|---|
  | NVIDIA GTX 600 / 700 (Kepler) | 471.41 or newer (their last is 474) | yes | GTX 750 Ti and newer | - |
  | NVIDIA GTX 750 / 900 / 10 / 16, RTX 20 / 30 | 522.25 or newer | yes | yes | - |
  | NVIDIA RTX 40 and newer | 522.25 or newer | yes | yes | yes |
  | AMD Radeon RX 400 and newer, Ryzen APUs (Vega and newer) | a current Adrenalin driver | yes | yes | RX 7000 / Radeon 700M and newer |

  The app picks NVIDIA's NVENC or AMD's AMF by the GPU your monitor is plugged
  into; for old NVIDIA drivers it switches to an encoder build made for them
  (`legacy\avcodec-63.dll`). Tested on an RTX 3070, with both encoder builds;
  the AMD path follows the same code but hasn't been tried on AMD hardware yet,
  nor the legacy build on a real GTX 600/700.
- **The monitor you record plugged into that GPU.** On a desktop, use the
  graphics card's outputs, not the motherboard's. On most laptops with NVIDIA
  graphics the built-in screen is wired to the integrated GPU (Optimus); with an
  Intel CPU that screen can't be recorded as it is: switch the laptop to its
  discrete-GPU mode (MUX switch / Advanced Optimus, in the vendor's app or the
  BIOS), or record a monitor on a port wired to the NVIDIA GPU. (With an AMD CPU
  the built-in screen is on the Radeon graphics, which records fine.) The app
  says when a monitor is on a GPU it can't record from.
- **Memory for Instant Replay**: the clip lives in RAM, about 1.5 GB for the
  default 5 minutes at 40 Mbps (Settings shows the figure for yours). Short on
  RAM? Keep the buffer on disk instead (Settings > Instant Replay).

**Not supported yet: Intel graphics** (Arc cards and Intel CPUs' integrated
graphics). Upstream handles Intel on Linux through VAAPI; here that would be
Intel Quick Sync, which isn't wired up yet.

See `PORTING_NOTES.md` for what came from upstream and what was rewritten.

## Credits

- **Alan Hexfury**: made by.
- **Claude** (Anthropic): ported to Windows with.
- **GPU Screen Recorder** by dec05eba
  (<https://git.dec05eba.com/gpu-screen-recorder/about/>): the original Linux
  recorder this is ported from. Its replay buffer, recording and encoder design
  carried over.
- Built with FFmpeg, NVIDIA NVENC, Microsoft WebView2, the Xbox Game Bar SDK
  and Inno Setup.

License: GPL-3.0, like upstream.

## Releases

Bumping the version in `src/version.h` and pushing to `main` makes the
`Release` workflow (`.github/workflows/release.yml`) build the installer on
GitHub and publish it as release `v<version>`. Installed copies pick it up on
their next launch.
