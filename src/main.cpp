// GPU Screen Recorder for Windows: tray app.
// Takes the place of upstream's GPU Screen Recorder UI (hotkeys, notifications)
// and its signal interface (SIGUSR1 = save replay, ...).
//
// Command line:
//   gsr-win.exe                     start in the tray
//   gsr-win.exe --save-replay       tell the running instance to save a replay
//               --save-replay-1min / --save-replay-10min
//               --toggle-replay / --toggle-record / --quit
//   gsr-win.exe --record <seconds> <file.mp4> [monitor]     record, then exit (testing)
//   gsr-win.exe --replay-test <warm> <save> <dir> [monitor] fill the buffer, save, exit
//   gsr-win.exe --list                           monitors and audio devices
//   gsr-win.exe --update-test <owner/repo> <version>  update check + changelog as that version
//   gsr-win.exe --overlay-test <seconds> [monitor]   status icon: ring, then ring + dot
//   GSR_TEST_UPDATE=<owner/repo>@<version>   the app's own update check acts as that
//                                            version against that repo (testing)
//   GSR_TEST_SIDE_BY_SIDE=1   run the tray app beside an installed copy: own instance
//                             lock and window, log gsr-sbs.log, no hotkeys, Game Bar
//                             shortcuts, widget link, link handler, update check or overlay
//   GSR_TEST_FAIL_STARTS=<n>  the first n session starts fail (Instant Replay retry)
//   GSR_TEST_FATAL_AFTER=<s>  one session error s seconds after Instant Replay is on

#include "util.h"
#include "config.h"
#include "recorder.h"
#include "capture.h"
#include "audio_capture.h"
#include "settings_window.h"
#include "version.h"
#include "updater.h"
#include "ffmpeg_loader.h"
#include "overlay.h"
#include <commctrl.h> // TASKDIALOGCONFIG (the function itself is looked up at runtime)

#include <shellapi.h>
#include <shlobj.h>
#include <appmodel.h>
#include <thread>
extern "C" {
#include <libavutil/log.h>
}
#include <shlwapi.h>
#include <mmsystem.h>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <memory>
#include <vector>
#include <string>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

using namespace gsr;

namespace {

// Both change under GSR_TEST_SIDE_BY_SIDE, so a test copy can't reach the real one.
const wchar_t *kWindowClass = L"GSRWindowsTrayWindow";
const wchar_t *kMutexName = L"Local\\GSRWindowsSingleInstance";
bool g_side_by_side = false;

int env_int(const wchar_t *name) {
    wchar_t value[32] = {};
    return GetEnvironmentVariableW(name, value, 32) ? _wtoi(value) : 0;
}
const wchar_t *kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
const wchar_t *kRunValue = L"GPU Screen Recorder";

enum : UINT {
    WM_TRAY = WM_APP + 1,
    WM_COMMAND_FROM_INSTANCE,  // wParam = Command
    WM_REPLAY_SAVED,           // lParam = Event*
    WM_RECORDING_STOPPED,      // lParam = Event*
    WM_SESSION_FATAL,          // lParam = Event*
    WM_WIDGET_PACKAGE_DONE,    // wParam = add?, lParam = result (0 ok, 1 failed, 2 cancelled)
    WM_UPDATE_CHECKED,         // wParam = manual?, lParam = UpdateInfo*
    WM_UPDATE_DOWNLOADED,      // lParam = Event* (path, or message on failure)
};

enum Command : WPARAM {
    CMD_SAVE_REPLAY = 1, CMD_SAVE_REPLAY_1MIN, CMD_SAVE_REPLAY_10MIN,
    CMD_TOGGLE_REPLAY, CMD_TOGGLE_RECORD, CMD_QUIT, CMD_ALREADY_RUNNING, CMD_SETTINGS, CMD_SHOW_LAST,
};

enum MenuId : UINT {
    ID_REPLAY_TOGGLE = 100, ID_SAVE_REPLAY, ID_SAVE_1MIN, ID_SAVE_10MIN, ID_RECORD_TOGGLE,
    ID_OPEN_FOLDER, ID_OPEN_SETTINGS, ID_RELOAD, ID_OPEN_LOG, ID_AUTOSTART, ID_EXIT,
    ID_AUDIO_MIX, ID_AUDIO_EXCLUDE, ID_SETTINGS, ID_OPEN_PREVIOUS_LOG,
    ID_AUDIO_BASE = 1000, // + index into menu_audio_sources_
};

enum HotkeyId { HK_SAVE = 1, HK_SAVE_1MIN, HK_SAVE_10MIN, HK_TOGGLE_REPLAY, HK_TOGGLE_RECORD };

// Wall-clock milliseconds since 1970 (shared with the Game Bar widget).
int64_t unix_ms() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    const int64_t t = ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (t - 116444736000000000LL) / 10000;
}

struct Event {
    bool ok = false;
    std::wstring path;
    double seconds = 0.0;
    std::string message;
};

// ---------------------------------------------------------------------------
// Sounds: short synthesized tones, so no sound files ship with the program
// ---------------------------------------------------------------------------

std::vector<uint8_t> make_tone_wav(std::initializer_list<std::pair<double, double>> notes /* Hz, seconds */) {
    const int rate = 44100;
    std::vector<int16_t> samples;
    for(const auto &[hz, seconds] : notes) {
        const int n = (int)(seconds * rate);
        for(int i = 0; i < n; ++i) {
            const double t = (double)i / rate;
            const double env = std::min(1.0, std::min(t / 0.005, (seconds - t) / 0.03)); // click-free edges
            samples.push_back((int16_t)(std::sin(2.0 * 3.14159265358979 * hz * t) * env * 0.25 * 32767));
        }
    }
    const uint32_t data_size = (uint32_t)(samples.size() * 2);
    std::vector<uint8_t> wav(44 + data_size);
    auto put32 = [&](size_t off, uint32_t v) { memcpy(&wav[off], &v, 4); };
    auto put16 = [&](size_t off, uint16_t v) { memcpy(&wav[off], &v, 2); };
    memcpy(&wav[0], "RIFF", 4); put32(4, 36 + data_size); memcpy(&wav[8], "WAVE", 4);
    memcpy(&wav[12], "fmt ", 4); put32(16, 16); put16(20, 1); put16(22, 1); put32(24, rate); put32(28, rate * 2); put16(32, 2); put16(34, 16);
    memcpy(&wav[36], "data", 4); put32(40, data_size);
    memcpy(&wav[44], samples.data(), data_size);
    return wav;
}

const std::vector<uint8_t> &sound_saved()   { static auto w = make_tone_wav({{880, 0.07}, {1320, 0.11}}); return w; }
const std::vector<uint8_t> &sound_start()   { static auto w = make_tone_wav({{1046, 0.12}}); return w; }
const std::vector<uint8_t> &sound_stop()    { static auto w = make_tone_wav({{1046, 0.07}, {698, 0.12}}); return w; }
const std::vector<uint8_t> &sound_error()   { static auto w = make_tone_wav({{330, 0.18}}); return w; }

// ---------------------------------------------------------------------------
// App
// ---------------------------------------------------------------------------

static void show_in_folder(const std::wstring &path);

// ---------------------------------------------------------------------------
// Xbox Game Bar widget package (widget/). Unsigned package: adding it needs an
// administrator prompt, and Windows 11.
// ---------------------------------------------------------------------------

const wchar_t *kWidgetFamily = L"GSR.GameBarWidget_zqy7jpre5eqqt"; // name + hash of its publisher

bool widget_package_installed() {
    UINT32 count = 0, buffer_len = 0;
    const LONG r = GetPackagesByPackageFamily(kWidgetFamily, &count, nullptr, &buffer_len, nullptr);
    return (r == ERROR_SUCCESS || r == ERROR_INSUFFICIENT_BUFFER) && count > 0;
}

// widget\GsrWidget.msix next to the installed exe, or the dev build's widget\out.
std::wstring widget_package_file() {
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    std::wstring dir(exe);
    dir.resize(dir.find_last_of(L'\\'));
    for(const std::wstring &candidate : { dir + L"\\widget\\GsrWidget.msix", dir + L"\\..\\widget\\out\\GsrWidget.msix" })
        if(GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES)
            return candidate;
    return L"";
}

DWORD windows_build() {
    wchar_t build[16] = {};
    DWORD size = sizeof(build);
    RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuildNumber", RRF_RT_REG_SZ, nullptr, build, &size);
    return (DWORD)_wtoi(build);
}

class App {
public:
    int run(HINSTANCE instance, bool open_settings_at_start = false);
    LRESULT handle(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

private:
    void load_settings();
    void register_hotkeys(bool quiet = false);
    void open_settings();
    std::string settings_state_json();
    std::string apply_settings(const std::string &ini);
    void open_thing(const std::string &what);
    void change_gamebar_widget(bool add);
    bool widget_job_running_ = false;

    // Updates (updater.cpp): checked once per launch, asked at most once per launch.
    void start_update_check(bool manual);
    void on_update_checked(std::unique_ptr<UpdateInfo> info, bool manual);
    void ask_about_update();
    void install_update();
    void announce_if_updated();
    std::string update_json();            // the found update and its changelog, for Settings
    std::unique_ptr<UpdateInfo> update_;  // newest release found, if newer
    bool update_asked_ = false;
    bool update_busy_ = false;
    void unregister_hotkeys();
    // |error| gets the reason when it fails; |quiet| leaves the notification to the caller.
    bool ensure_session(std::string *error = nullptr, bool quiet = false);
    void stop_session_if_idle();
    void set_replay(bool on);
    // Instant Replay that should be on but couldn't start (right after sign-in the
    // display or audio may not be ready, or the session hit an error): tried again
    // every 5 s for a minute, then every 30 s, until it runs or is turned off.
    void schedule_replay_retry(const std::string &error);
    void retry_replay_if_due();
    bool replay_active() const { return replay_on_ || replay_wanted_; }
    bool replay_wanted_ = false;       // on, or waiting to start
    double replay_retry_at_ = 0.0;     // clock_seconds() of the next try, 0 = none
    int replay_failures_ = 0;          // tries that failed since it was wanted
    bool replay_failure_noticed_ = false; // told the user it's waiting, so tell them when it runs
    double last_fatal_notice_ = -1e9;
    // The tray icon can't be added while Explorer is still starting at sign-in.
    bool tray_added_ = false;
    double next_tray_try_ = 0.0;
    void save_replay(int seconds);
    void toggle_record();
    std::wstring output_dir_for_now();
    void add_tray_icon();
    void update_tray();
    // The on-screen indicator for the current state (also on the timer, to follow
    // the recorded monitor and stay on top).
    void update_overlay();
    StatusOverlay overlay_;
    int overlay_ticks_ = 0;
    // |click_path|: file to show in Explorer (selected) when the notification is clicked.
    void notify(const std::wstring &title, const std::wstring &text, bool error = false, const std::wstring &click_path = L"");
    std::wstring notify_click_path_;
    void play(const std::vector<uint8_t> &wav);
    void show_menu();
    HMENU build_audio_menu();
    void toggle_audio_source(const std::string &source);
    void toggle_audio_exclude();
    void apply_audio_change();
    bool restart_session(const wchar_t *what, bool notify_user = true);
    bool autostart_enabled();
    void set_autostart(bool on);

    HWND hwnd_ = nullptr;
    UINT taskbar_created_msg_ = 0;
    NOTIFYICONDATAW nid_ = {};
    HICON icons_[3] = {}; // idle, replay, recording
    Config config_;
    std::unique_ptr<Recorder> session_;
    bool replay_on_ = false;
    bool recording_ = false;
    bool saving_replay_ = false;

    // Game Bar widget link (widget/main.cpp has the other side).
    void widget_tick();
    void write_widget_status();
    void register_url_protocol();
    std::wstring widget_dir_;      // ...\Packages\GSR.GameBarWidget_<hash>\LocalState
    double next_widget_scan_ = 0.0, next_heartbeat_ = 0.0;
    int64_t recording_since_ms_ = 0, last_saved_ms_ = 0;
    std::wstring last_saved_;
    std::string last_error_;
    std::wstring current_recording_path_;
    std::vector<std::string> menu_audio_sources_; // what each Audio tracks item toggles
    HINSTANCE instance_ = nullptr;
    SettingsWindow settings_;
    bool restart_after_recording_ = false; // settings saved during a recording
};

App *g_app = nullptr;

HICON make_dot_icon(COLORREF fill, bool ring) {
    const int size = GetSystemMetrics(SM_CXSMICON) * 2; // crisp at 200% scaling too
    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000; bi.bV5GreenMask = 0x0000FF00; bi.bV5BlueMask = 0x000000FF; bi.bV5AlphaMask = 0xFF000000;
    void *bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    uint32_t *px = (uint32_t*)bits;
    const double c = (size - 1) / 2.0;
    const double outer = size * 0.46, inner = size * 0.30;
    const uint32_t r = GetRValue(fill), g = GetGValue(fill), b = GetBValue(fill);
    for(int y = 0; y < size; ++y) {
        for(int x = 0; x < size; ++x) {
            const double d = std::hypot(x - c, y - c);
            // Ring (white) around a filled dot, anti-aliased edges.
            double a_dot = std::clamp((ring ? inner : outer) - d + 0.5, 0.0, 1.0);
            double a_ring = ring ? std::clamp(outer - d + 0.5, 0.0, 1.0) * std::clamp(d - (inner + 1.2) + 0.5, 0.0, 1.0) : 0.0;
            const double a = std::max(a_dot, a_ring);
            uint32_t cr = a_dot >= a_ring ? r : 235, cg = a_dot >= a_ring ? g : 235, cb = a_dot >= a_ring ? b : 235;
            const uint32_t A = (uint32_t)(a * 255);
            px[y * size + x] = (A << 24) | ((cr * A / 255) << 16) | ((cg * A / 255) << 8) | (cb * A / 255);
        }
    }
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii = { TRUE, 0, 0, mask, color };
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if(g_app)
        return g_app->handle(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void App::load_settings() {
    config_ = load_config(config_path());
    if(g_side_by_side) {
        config_.overlay_enabled = false; // the installed copy draws its own
        config_.sounds = false;
    }
}

// ---------------------------------------------------------------------------
// Game Bar shortcuts. Windows keeps Win+Alt+G / Win+Alt+R registered for Game
// Bar even with its capture turned off, so RegisterHotKey can't have them. A
// low-level keyboard hook sees keys before Windows' hotkey handling: we act on
// them and swallow them, so Game Bar never reacts. (Same technique as
// AutoHotkey and Discord's push-to-talk. Like those, it can't see keys while an
// app running as administrator is focused.)
// ---------------------------------------------------------------------------

HHOOK g_keyboard_hook = nullptr;
HWND g_hook_target = nullptr;
DWORD g_swallowed_vk = 0; // key whose down was swallowed; swallow its repeats and up too

void mask_start_menu() {
    // Releasing Win after a swallowed combo would open Start; an unassigned
    // key press in between makes Windows treat Win as "used" (AutoHotkey's trick).
    INPUT in[2] = {};
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wVk = in[1].ki.wVk = 0xE8;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
}

LRESULT CALLBACK keyboard_hook_proc(int code, WPARAM wp, LPARAM lp) {
    if(code == HC_ACTION) {
        const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT*)lp;
        const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
        // Injected keys count too (Stream Deck / macro tools sending Win+Alt+G).
        if(k->vkCode != 0xE8) {
            if(g_swallowed_vk != 0 && k->vkCode == g_swallowed_vk) {
                if(!down)
                    g_swallowed_vk = 0;
                return 1; // auto-repeat or release of a key we already handled
            }
            if(down && (k->vkCode == 'G' || k->vkCode == 'R')) {
                const bool win = ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) != 0;
                const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
                const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
                const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                if(win && alt && !ctrl && !shift) {
                    // Game Bar: Win+Alt+G = "record that", Win+Alt+R = start/stop recording.
                    PostMessageW(g_hook_target, WM_COMMAND_FROM_INSTANCE, k->vkCode == 'G' ? CMD_SAVE_REPLAY : CMD_TOGGLE_RECORD, 0);
                    g_swallowed_vk = k->vkCode;
                    mask_start_menu();
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(g_keyboard_hook, code, wp, lp);
}

void App::register_hotkeys(bool quiet) {
    if(config_.gamebar_shortcuts && !g_keyboard_hook) {
        g_hook_target = hwnd_;
        g_keyboard_hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard_hook_proc, GetModuleHandleW(nullptr), 0);
        if(g_keyboard_hook)
            GSR_INFO("Game Bar shortcuts taken over: Win+Alt+G = save replay, Win+Alt+R = record");
        else
            GSR_WARN("could not install the keyboard hook for the Game Bar shortcuts (error %lu)", GetLastError());
    }

    struct { int id; const Hotkey *hk; const char *what; } keys[] = {
        { HK_SAVE, &config_.hk_save_replay, "save replay" },
        { HK_SAVE_1MIN, &config_.hk_save_replay_1min, "save last minute" },
        { HK_SAVE_10MIN, &config_.hk_save_replay_10min, "save last 10 minutes" },
        { HK_TOGGLE_REPLAY, &config_.hk_toggle_replay, "Instant Replay on/off" },
        { HK_TOGGLE_RECORD, &config_.hk_toggle_record, "record" },
    };
    std::wstring failed;
    for(const auto &k : keys) {
        if(k.hk->vk == 0)
            continue;
        if(RegisterHotKey(hwnd_, k.id, k.hk->modifiers | MOD_NOREPEAT, k.hk->vk)) {
            GSR_INFO("hotkey %s = %s", k.hk->text.c_str(), k.what);
        } else {
            GSR_WARN("hotkey %s (%s) is taken by another program", k.hk->text.c_str(), k.what);
            if(!failed.empty()) failed += L", ";
            failed += to_wide(k.hk->text);
        }
    }
    if(!failed.empty() && !quiet)
        notify(L"Hotkeys in use", L"Another program owns " + failed + L". Pick different keys in Settings > Hotkeys (tools\\hotkey_owner in the install folder can tell you which program it is).", true);
}

void App::unregister_hotkeys() {
    for(int id = HK_SAVE; id <= HK_TOGGLE_RECORD; ++id)
        UnregisterHotKey(hwnd_, id);
    if(g_keyboard_hook) {
        UnhookWindowsHookEx(g_keyboard_hook);
        g_keyboard_hook = nullptr;
    }
}

bool App::ensure_session(std::string *error_out, bool quiet) {
    if(session_)
        return true;
    auto session = std::make_unique<Recorder>();
    RecorderCallbacks cb;
    HWND hwnd = hwnd_;
    cb.replay_saved = [hwnd](bool ok, const std::wstring &path, double seconds) {
        PostMessageW(hwnd, WM_REPLAY_SAVED, 0, (LPARAM)new Event{ ok, path, seconds, "" });
    };
    cb.recording_stopped = [hwnd](bool ok, const std::wstring &path) {
        PostMessageW(hwnd, WM_RECORDING_STOPPED, 0, (LPARAM)new Event{ ok, path, 0.0, "" });
    };
    cb.fatal_error = [hwnd](const std::string &message) {
        PostMessageW(hwnd, WM_SESSION_FATAL, 0, (LPARAM)new Event{ false, L"", 0.0, message });
    };
    std::string error;
    static int test_failures_left = env_int(L"GSR_TEST_FAIL_STARTS");
    const bool test_fail = test_failures_left > 0;
    if(test_fail) {
        --test_failures_left;
        error = "test: session start refused (GSR_TEST_FAIL_STARTS)";
    }
    if(test_fail || !session->start(config_, cb, &error)) {
        if(error.empty())
            error = "unknown error";
        if(error_out)
            *error_out = error;
        if(!quiet)
            notify(L"Can't start recording", to_wide(error), true);
        return false;
    }
    session_ = std::move(session);
    return true;
}

void App::schedule_replay_retry(const std::string &error) {
    ++replay_failures_;
    const double delay = replay_failures_ <= 12 ? 5.0 : 30.0;
    replay_retry_at_ = clock_seconds() + delay;
    // Every failure for the first minute, then every tenth, so a long wait can't flood the log.
    if(replay_failures_ <= 12 || replay_failures_ % 10 == 0)
        GSR_WARN("Instant Replay couldn't start (try %d): %s; trying again in %.0f s", replay_failures_, error.c_str(), delay);
    if(!replay_failure_noticed_) {
        replay_failure_noticed_ = true;
        notify(L"Instant Replay is waiting", to_wide(error) + L"\nTrying again every few seconds.", true);
    }
}

void App::retry_replay_if_due() {
    if(replay_wanted_ && !replay_on_ && replay_retry_at_ > 0.0 && clock_seconds() >= replay_retry_at_) {
        replay_retry_at_ = 0.0;
        set_replay(true);
    }
}

void App::stop_session_if_idle() {
    if(session_ && !replay_on_ && !recording_)
        session_.reset();
}

void App::set_replay(bool on) {
    if(!on && replay_wanted_ && !replay_on_) {
        // Turned off while it was waiting to start: stop trying.
        replay_wanted_ = false;
        replay_retry_at_ = 0.0;
        replay_failures_ = 0;
        replay_failure_noticed_ = false;
        GSR_INFO("Instant Replay off (it was waiting to start)");
        update_tray();
        return;
    }
    if(on == replay_on_)
        return;
    if(on) {
        replay_wanted_ = true;
        std::string error;
        if(!ensure_session(&error, true)) {
            schedule_replay_retry(error);
            update_tray();
            return;
        }
        session_->set_replay_enabled(true);
        replay_on_ = true;
        GSR_INFO("Instant Replay on (%d s, %s)", config_.replay_seconds, config_.replay_on_disk ? "on disk" : "in RAM");
        if(replay_failures_ > 0)
            GSR_INFO("Instant Replay started after %d failed tr%s", replay_failures_, replay_failures_ == 1 ? "y" : "ies");
        if(replay_failure_noticed_)
            notify(L"Instant Replay is on", L"It's running now.");
        replay_retry_at_ = 0.0;
        replay_failures_ = 0;
        replay_failure_noticed_ = false;
        if(config_.replay_on_disk) {
            // Rough need: the bitrate (or 50 Mbps for quality modes) over the buffer length, plus 20%.
            const double mbps = config_.bitrate_mode == BitrateMode::CBR ? config_.bitrate_kbps / 1000.0 : 50.0;
            const double needed = mbps * 1e6 / 8.0 * config_.replay_seconds * 1.2;
            ULARGE_INTEGER free_bytes = {};
            if(GetDiskFreeSpaceExW(config_.replay_folder.c_str(), &free_bytes, nullptr, nullptr) && (double)free_bytes.QuadPart < needed) {
                wchar_t text[256];
                swprintf(text, 256, L"The replay buffer needs about %.1f GB but %s has %.1f GB free. Shorten the replay or pick another folder in Settings.",
                         needed / 1e9, config_.replay_folder.c_str(), free_bytes.QuadPart / 1e9);
                notify(L"Low disk space for Instant Replay", text, true);
            }
        }
    } else {
        if(session_)
            session_->set_replay_enabled(false);
        replay_on_ = false;
        replay_wanted_ = false;
        GSR_INFO("Instant Replay off");
        stop_session_if_idle();
    }
    update_tray();
}

std::wstring App::output_dir_for_now() {
    std::wstring dir = config_.output_folder;
    if(config_.game_folders)
        dir += L"\\" + foreground_app_name();
    create_directories(dir);
    return dir;
}

void App::save_replay(int seconds) {
    if(replay_wanted_ && !replay_on_) {
        notify(L"Instant Replay is still starting", L"Nothing is buffered yet. It's tried again every few seconds (the log says why it waits).", true);
        return;
    }
    if(!replay_on_ || !session_) {
        notify(L"Instant Replay is off", L"Turn it on first (" + to_wide(config_.hk_toggle_replay.text) + L" or the tray menu).", true);
        return;
    }
    if(seconds > config_.replay_seconds)
        seconds = config_.replay_seconds;
    const std::wstring path = output_dir_for_now() + L"\\Replay_" + timestamp_for_filename() + L"." + to_wide(config_.container);
    if(!session_->save_replay(seconds, path)) {
        GSR_INFO("replay save ignored: one is already being written");
        return;
    }
    saving_replay_ = true;
}

void App::toggle_record() {
    if(recording_) {
        if(session_)
            session_->stop_recording();
        recording_ = false;
        recording_since_ms_ = 0;
        update_tray();
        stop_session_if_idle(); // finishes the file before returning
        if(restart_after_recording_) {
            restart_after_recording_ = false;
            restart_session(L"Settings applied");
            unregister_hotkeys();
            register_hotkeys();
            settings_.refresh();
        }
        return;
    }
    if(!ensure_session())
        return;
    const std::wstring path = output_dir_for_now() + L"\\Video_" + timestamp_for_filename() + L"." + to_wide(config_.container);
    if(!session_->start_recording(path)) {
        notify(L"Recording failed", L"Could not create " + path, true);
        stop_session_if_idle();
        return;
    }
    recording_ = true;
    current_recording_path_ = path;
    recording_since_ms_ = unix_ms();
    if(config_.sounds)
        play(sound_start());
    update_tray();
}

// ---------------------------------------------------------------------------
// Game Bar widget link. The widget is sandboxed and can only use its own data
// folder, which we can reach: status.ini goes there, command.txt comes back.
// ---------------------------------------------------------------------------

void App::widget_tick() {
    if(g_side_by_side)
        return; // the widget belongs to the installed copy
    const double now = clock_seconds();
    if(widget_dir_.empty()) {
        if(now < next_widget_scan_)
            return;
        next_widget_scan_ = now + 5.0;
        wchar_t local[MAX_PATH];
        if(!GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH))
            return;
        const std::wstring packages = std::wstring(local) + L"\\Packages\\";
        WIN32_FIND_DATAW fd;
        HANDLE find = FindFirstFileW((packages + L"GSR.GameBarWidget_*").c_str(), &fd);
        if(find == INVALID_HANDLE_VALUE)
            return;
        FindClose(find);
        const std::wstring dir = packages + fd.cFileName + L"\\LocalState";
        if(GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES)
            return;
        widget_dir_ = dir;
        GSR_INFO("Game Bar widget found");
        write_widget_status();
    }

    // A command from the widget: "<command> <id>\nend\n" (the end line means it's complete).
    const std::wstring command_file = widget_dir_ + L"\\command.txt";
    FILE *f = _wfopen(command_file.c_str(), L"rb");
    if(f) {
        char buf[256] = {};
        const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        const std::string text(buf, n);
        if(text.find("\nend") != std::string::npos) {
            DeleteFileW(command_file.c_str());
            const std::string command = text.substr(0, text.find_first_of(" \r\n"));
            GSR_INFO("widget: %s", command.c_str());
            if(command == "save-replay")           save_replay(config_.replay_seconds);
            else if(command == "save-replay-1min") save_replay(60);
            else if(command == "toggle-record")    toggle_record();
            else if(command == "toggle-replay")    set_replay(!replay_active());
            else if(command == "open-settings")    open_settings();
            else if(command == "show-last")        { if(!last_saved_.empty()) show_in_folder(last_saved_); else open_thing("folder"); }
            write_widget_status();
        }
    }

    if(now >= next_heartbeat_)
        write_widget_status();
}

void App::write_widget_status() {
    if(widget_dir_.empty())
        return;
    next_heartbeat_ = clock_seconds() + 2.0;
    const std::wstring tmp = widget_dir_ + L"\\status.tmp";
    FILE *f = _wfopen(tmp.c_str(), L"wb");
    if(!f) {
        GSR_INFO("Game Bar widget folder gone (uninstalled?)");
        widget_dir_.clear();
        return;
    }
    fprintf(f, "heartbeat=%lld\n", (long long)unix_ms());
    fprintf(f, "replay=%d\nreplay_seconds=%d\n", replay_on_ ? 1 : 0, config_.replay_seconds);
    fprintf(f, "recording=%d\nrecording_since=%lld\n", recording_ ? 1 : 0, (long long)recording_since_ms_);
    fprintf(f, "saving=%d\n", saving_replay_ ? 1 : 0);
    fprintf(f, "last_saved=%s\nlast_saved_time=%lld\nlast_error=%s\n", to_utf8(last_saved_).c_str(), (long long)last_saved_ms_, last_error_.c_str());
    fclose(f);
    MoveFileExW(tmp.c_str(), (widget_dir_ + L"\\status.ini").c_str(), MOVEFILE_REPLACE_EXISTING);
}

// gsrwin: links start the app (the widget's "Start" button) or forward a command.
void App::register_url_protocol() {
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    const std::wstring command = L"\"" + std::wstring(exe) + L"\" \"%1\"";
    HKEY key;
    if(RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\gsrwin", 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        const wchar_t *name = L"URL:GPU Screen Recorder";
        RegSetValueExW(key, nullptr, 0, REG_SZ, (const BYTE*)name, (DWORD)((wcslen(name) + 1) * sizeof(wchar_t)));
        RegSetValueExW(key, L"URL Protocol", 0, REG_SZ, (const BYTE*)L"", sizeof(wchar_t));
        RegCloseKey(key);
    }
    if(RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\gsrwin\\shell\\open\\command", 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
        RegSetValueExW(key, nullptr, 0, REG_SZ, (const BYTE*)command.c_str(), (DWORD)((command.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(key);
    }

    // Also register the "Default apps" way (RegisteredApplications + Capabilities),
    // which Windows' app launcher consults for links opened by sandboxed apps.
    auto set_str = [](const wchar_t *path, const wchar_t *name, const std::wstring &value) {
        HKEY k;
        if(RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
            RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t)));
            RegCloseKey(k);
        }
    };
    set_str(L"Software\\Classes\\GSRWindows.Link", nullptr, L"GPU Screen Recorder link");
    set_str(L"Software\\Classes\\GSRWindows.Link", L"URL Protocol", L"");
    set_str(L"Software\\Classes\\GSRWindows.Link\\shell\\open\\command", nullptr, command);
    set_str(L"Software\\GSR-Windows\\Capabilities", L"ApplicationName", L"GPU Screen Recorder");
    set_str(L"Software\\GSR-Windows\\Capabilities", L"ApplicationDescription", L"Instant Replay and recording");
    set_str(L"Software\\GSR-Windows\\Capabilities\\URLAssociations", L"gsrwin", L"GSRWindows.Link");
    set_str(L"Software\\RegisteredApplications", L"GPU Screen Recorder", L"Software\\GSR-Windows\\Capabilities");
}

void App::play(const std::vector<uint8_t> &wav) {
    PlaySoundW((LPCWSTR)wav.data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

// Opens an Explorer window on the file's folder with the file selected.
// Falls back to just the folder if the file is gone.
static void show_in_folder(const std::wstring &path) {
    claim_foreground_right(); // so the Explorer window can come to the front
    if(GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
        if(PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path.c_str())) {
            const HRESULT hr = SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
            ILFree(pidl);
            if(SUCCEEDED(hr))
                return;
        }
    }
    const std::wstring folder = path.substr(0, path.find_last_of(L"\\/"));
    ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void App::notify(const std::wstring &title, const std::wstring &text, bool error, const std::wstring &click_path) {
    if(error) {
        GSR_WARN("%s: %s", to_utf8(title).c_str(), to_utf8(text).c_str());
        if(config_.sounds)
            play(sound_error());
    }
    if(!config_.notifications && !error)
        return;
    notify_click_path_ = click_path;
    nid_.uFlags = NIF_INFO;
    nid_.dwInfoFlags = (error ? NIIF_WARNING : NIIF_INFO) | NIIF_NOSOUND;
    wcsncpy_s(nid_.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(nid_.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid_);
}

// Adds the tray icon with click messages and the hover name. NOTIFYICON_VERSION_4
// (rich click messages) hides the standard tooltip unless NIF_SHOWTIP is set.
// Right after sign-in Explorer may not take it yet; the timer tries again every
// 2 s (and Explorer's TaskbarCreated message also brings us back here).
void App::add_tray_icon() {
    nid_.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP | NIF_MESSAGE;
    if(!Shell_NotifyIconW(NIM_ADD, &nid_)) {
        // Already there (Explorer kept it): a modify is enough.
        if(!Shell_NotifyIconW(NIM_MODIFY, &nid_)) {
            if(!tray_added_ && next_tray_try_ == 0.0)
                GSR_WARN("tray icon not added yet (Explorer still starting?); trying again every 2 s");
            tray_added_ = false;
            next_tray_try_ = clock_seconds() + 2.0;
            return;
        }
    }
    if(next_tray_try_ != 0.0)
        GSR_INFO("tray icon added");
    tray_added_ = true;
    next_tray_try_ = 0.0;
    nid_.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid_);
}

void App::update_tray() {
    nid_.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid_.hIcon = icons_[recording_ ? 2 : replay_on_ ? 1 : 0];
    std::wstring tip = L"GPU Screen Recorder";
    if(recording_) tip += L"\nRecording";
    if(replay_on_) tip += L"\nInstant Replay on (" + std::to_wstring(config_.replay_seconds) + L" s)";
    else if(replay_wanted_) tip += L"\nInstant Replay waiting to start";
    if(!recording_ && !replay_active()) tip += L"\nIdle";
    wcsncpy_s(nid_.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid_);
    write_widget_status();
    update_overlay();
}

void App::update_overlay() {
    const OverlayState state = recording_ ? OverlayState::Recording : replay_on_ ? OverlayState::Replay : OverlayState::Hidden;
    overlay_.update(instance_, state, session_ ? session_->current_monitor() : nullptr, config_);
}

bool App::autostart_enabled() {
    wchar_t value[MAX_PATH * 2];
    DWORD size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kRunValue, RRF_RT_REG_SZ, nullptr, value, &size) == ERROR_SUCCESS;
}

void App::set_autostart(bool on) {
    HKEY key;
    if(RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return;
    if(on) {
        wchar_t exe[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
        // --tray: at sign-in it waits quietly in the tray instead of opening Settings.
        const std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --tray";
        RegSetValueExW(key, kRunValue, 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, kRunValue);
    }
    RegCloseKey(key);
}

// ---------------------------------------------------------------------------
// Audio tracks menu: every ticked item is its own track (ShadowPlay's
// per-device tracks, plus per-app tracks)
// ---------------------------------------------------------------------------

static bool is_desktop_source(const std::string &s) {
    return s == "default_output" || s.rfind("desktop_except:", 0) == 0;
}

// Index of the single-source track for |source|, or -1.
static int find_track(const std::vector<AudioTrackConfig> &tracks, const std::string &source) {
    for(size_t i = 0; i < tracks.size(); ++i) {
        if(tracks[i].sources.size() != 1)
            continue;
        const std::string &s = tracks[i].sources[0];
        if(s == source || (source == "default_output" && is_desktop_source(s)))
            return (int)i;
    }
    return -1;
}

HMENU App::build_audio_menu() {
    menu_audio_sources_.clear();
    HMENU m = CreatePopupMenu();
    auto item = [&](const std::string &source, const std::string &label) {
        const bool on = find_track(config_.audio_tracks, source) >= 0;
        AppendMenuW(m, MF_STRING | (on ? MF_CHECKED : 0), ID_AUDIO_BASE + menu_audio_sources_.size(), to_wide(label).c_str());
        menu_audio_sources_.push_back(source);
    };
    auto header = [&](const wchar_t *text) {
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING | MF_GRAYED, 0, text);
    };

    item("default_output", "Desktop audio (everything you hear)");
    item("default_input", "Microphone (Windows default)");

    header(L"Output devices");
    for(const std::string &d : list_audio_devices(true))
        item(d, d);
    header(L"Input devices");
    for(const std::string &d : list_audio_devices(false))
        item(d, d);

    // Apps with audio right now, plus apps already given a track (even if closed).
    std::vector<std::string> apps = list_audio_apps();
    for(const AudioTrackConfig &t : config_.audio_tracks)
        for(const std::string &s : t.sources)
            if(s.rfind("app:", 0) == 0 && std::none_of(apps.begin(), apps.end(), [&](const std::string &a) { return _stricmp(a.c_str(), s.c_str() + 4) == 0; }))
                apps.push_back(s.substr(4));
    header(L"Apps (only that program)");
    if(apps.empty())
        AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"No app is playing audio right now");
    for(const std::string &a : apps)
        item("app:" + a, source_display_name("app:" + a));

    // Tracks mixing several sources (set in the config file) can be removed here.
    for(size_t i = 0; i < config_.audio_tracks.size(); ++i) {
        if(config_.audio_tracks[i].sources.size() < 2)
            continue;
        std::string label = "Mixed: ";
        for(size_t k = 0; k < config_.audio_tracks[i].sources.size(); ++k)
            label += (k ? " + " : "") + source_display_name(config_.audio_tracks[i].sources[k]);
        AppendMenuW(m, MF_STRING | MF_CHECKED, ID_AUDIO_BASE + menu_audio_sources_.size(), to_wide(label).c_str());
        menu_audio_sources_.push_back("#track:" + std::to_string(i));
    }

    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    // Leave the one isolated app out of the desktop track, so it isn't on two tracks.
    std::vector<std::string> app_tracks;
    std::string excluded;
    bool desktop = false;
    for(const AudioTrackConfig &t : config_.audio_tracks) {
        if(t.sources.size() != 1) continue;
        if(t.sources[0].rfind("app:", 0) == 0) app_tracks.push_back(t.sources[0].substr(4));
        if(t.sources[0].rfind("desktop_except:", 0) == 0) excluded = t.sources[0].substr(15);
        desktop |= is_desktop_source(t.sources[0]);
    }
    if(!excluded.empty()) {
        AppendMenuW(m, MF_STRING | MF_CHECKED, ID_AUDIO_EXCLUDE, to_wide("Leave " + source_display_name("app:" + excluded) + " out of Desktop audio").c_str());
    } else if(desktop && app_tracks.size() == 1) {
        AppendMenuW(m, MF_STRING, ID_AUDIO_EXCLUDE, to_wide("Leave " + source_display_name("app:" + app_tracks[0]) + " out of Desktop audio").c_str());
    } else {
        AppendMenuW(m, MF_STRING | MF_GRAYED, ID_AUDIO_EXCLUDE,
                    app_tracks.size() > 1 ? L"Leave app out of Desktop audio (Windows allows one app)" : L"Leave app out of Desktop audio (tick Desktop + one app)");
    }
    AppendMenuW(m, MF_STRING | (config_.audio_mix_track ? MF_CHECKED : 0), ID_AUDIO_MIX, L"Also add a mix of everything as track 1");
    AppendMenuW(m, MF_STRING | MF_GRAYED, 0, L"Changes restart Instant Replay");
    return m;
}

void App::toggle_audio_source(const std::string &source) {
    if(recording_) {
        notify(L"Audio not changed", L"Stop the recording first.", true);
        return;
    }
    auto &tracks = config_.audio_tracks;
    if(source.rfind("#track:", 0) == 0) {
        const size_t i = (size_t)atoi(source.c_str() + 7);
        if(i < tracks.size())
            tracks.erase(tracks.begin() + i);
    } else {
        const int i = find_track(tracks, source);
        if(i >= 0) {
            tracks.erase(tracks.begin() + i);
            // Unticking the app that desktop audio leaves out: put it back in desktop audio.
            if(source.rfind("app:", 0) == 0) {
                for(AudioTrackConfig &t : tracks)
                    if(t.sources.size() == 1 && t.sources[0] == "desktop_except:" + source.substr(4))
                        t.sources[0] = "default_output";
            }
        } else {
            tracks.push_back({ { source } });
        }
    }
    apply_audio_change();
}

void App::toggle_audio_exclude() {
    if(recording_) {
        notify(L"Audio not changed", L"Stop the recording first.", true);
        return;
    }
    auto &tracks = config_.audio_tracks;
    for(AudioTrackConfig &t : tracks) {
        if(t.sources.size() == 1 && t.sources[0].rfind("desktop_except:", 0) == 0) {
            t.sources[0] = "default_output";
            apply_audio_change();
            return;
        }
    }
    std::string app;
    for(const AudioTrackConfig &t : tracks)
        if(t.sources.size() == 1 && t.sources[0].rfind("app:", 0) == 0)
            app = t.sources[0].substr(4);
    for(AudioTrackConfig &t : tracks) {
        if(t.sources.size() == 1 && t.sources[0] == "default_output" && !app.empty()) {
            t.sources[0] = "desktop_except:" + app;
            apply_audio_change();
            return;
        }
    }
}

void App::apply_audio_change() {
    save_audio_settings(config_path(), config_.audio_tracks, config_.audio_mix_track);
    std::string summary;
    for(const AudioTrackConfig &t : config_.audio_tracks) {
        std::string name;
        for(size_t k = 0; k < t.sources.size(); ++k)
            name += (k ? " + " : "") + source_display_name(t.sources[k]);
        summary += (summary.empty() ? "" : ", ") + name;
    }
    GSR_INFO("audio tracks: %s%s", summary.empty() ? "none" : summary.c_str(),
             config_.audio_mix_track && config_.audio_tracks.size() > 1 ? " (+ mix as track 1)" : "");
    restart_session(L"Audio tracks changed");
}

// Re-reads the config and restarts the session (the replay buffer is lost:
// its audio streams no longer match). Refuses while recording.
bool App::restart_session(const wchar_t *what, bool notify_user) {
    if(recording_) {
        if(notify_user)
            notify(L"Not applied yet", L"Stop the recording first.", true);
        return false;
    }
    const bool was_replay = replay_active();
    replay_on_ = false;
    session_.reset();
    load_settings();
    if(was_replay)
        set_replay(true); // if it can't start now, it waits and retries
    update_tray();
    if(notify_user && (!was_replay || replay_on_))
        notify(what, was_replay ? L"Instant Replay restarted (the old buffer was cleared)." : L"Applies from the next recording.");
    return true;
}

// ---------------------------------------------------------------------------
// Settings window (settings_window.cpp hosts it, settings.html is the page)
// ---------------------------------------------------------------------------

void App::open_settings() {
    SettingsCallbacks cb;
    cb.state_json = [this] { return settings_state_json(); };
    cb.save = [this](const std::string &ini) { return apply_settings(ini); };
    cb.suspend_hotkeys = [this](bool suspended) {
        unregister_hotkeys();
        if(!suspended)
            register_hotkeys(true);
    };
    cb.set_autostart = [this](bool on) { set_autostart(on); };
    cb.open = [this](const std::string &what) { open_thing(what); };
    cb.gamebar_widget = [this](bool add) { change_gamebar_widget(add); };
    cb.check_updates = [this] { start_update_check(true); };
    cb.install_update = [this] { install_update(); };
    settings_.show(instance_, icons_[1], cb);
}

void App::open_thing(const std::string &what) {
    if(what == "config") {
        ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + config_path() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    } else if(what == "log") {
        ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + log_path() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
    } else if(what == "folder") {
        create_directories(config_.output_folder);
        ShellExecuteW(nullptr, L"open", config_.output_folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    } else if(what == "changes") {
        // The update's full diff on GitHub (only github.com links from the API are kept).
        if(update_) {
            const std::string &url = !update_->compare_url.empty() ? update_->compare_url : update_->page_url;
            if(url.rfind("https://github.com/", 0) == 0)
                ShellExecuteW(nullptr, L"open", to_wide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    } else if(what == "upstream") {
        // The original project (credits on the About page). Fixed URL: the page can't open arbitrary links.
        ShellExecuteW(nullptr, L"open", L"https://git.dec05eba.com/gpu-screen-recorder/about/", nullptr, nullptr, SW_SHOWNORMAL);
    } else if(what == "license") {
        // LICENSE.txt next to the installed exe, or the project's LICENSE for the dev build.
        wchar_t exe[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
        std::wstring dir(exe);
        dir.resize(dir.find_last_of(L'\\'));
        for(const std::wstring &candidate : { dir + L"\\LICENSE.txt", dir + L"\\..\\LICENSE" }) {
            if(GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
                ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + candidate + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
                break;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Updates: check once per launch, ask at most once per launch, install silently
// (the installer closes the app, updates in place, and starts it again).
// ---------------------------------------------------------------------------

void App::start_update_check(bool manual) {
    if(update_busy_)
        return;
    if(!update_check_configured()) {
        if(manual)
            settings_.notice("This build has no update source.");
        return;
    }
    update_busy_ = true;
    if(manual)
        settings_.notice("Checking for updates...");
    HWND hwnd = hwnd_;
    std::thread([hwnd, manual]() {
        // GSR_TEST_UPDATE=owner/repo@version: check as that version against that repo.
        wchar_t test[256] = {};
        const std::string override_spec = GetEnvironmentVariableW(L"GSR_TEST_UPDATE", test, 256) ? to_utf8(test) : "";
        const size_t at = override_spec.find('@');
        auto info = std::make_unique<UpdateInfo>(at != std::string::npos
            ? check_for_update_from(override_spec.substr(0, at), override_spec.substr(at + 1))
            : check_for_update());
        PostMessageW(hwnd, WM_UPDATE_CHECKED, manual ? 1 : 0, (LPARAM)info.release());
    }).detach();
}

void App::on_update_checked(std::unique_ptr<UpdateInfo> info, bool manual) {
    update_busy_ = false;
    if(!info->error.empty()) {
        GSR_INFO("update check: %s", info->error.c_str());
        if(manual)
            settings_.notice("Couldn't check for updates: " + info->error + ".");
        return;
    }
    if(!info->available) {
        if(manual)
            settings_.notice("You're up to date (" GSR_VERSION_STR ").");
        return;
    }
    update_ = std::move(info);
    settings_.refresh(); // Settings > General > Updates shows the changelog
    if(manual) {
        settings_.notice("Version " + update_->version + " is available.");
        update_asked_ = true;
        ask_about_update();
        return;
    }
    if(update_asked_)
        return; // asked once already this launch: no nagging
    update_asked_ = true;

    // Mid-game (fullscreen app, presentation, quiet hours): don't pop a dialog over
    // it; a notification waits instead, and clicking it brings the question up.
    QUERY_USER_NOTIFICATION_STATE state = QUNS_ACCEPTS_NOTIFICATIONS;
    SHQueryUserNotificationState(&state);
    if(state != QUNS_ACCEPTS_NOTIFICATIONS && state != QUNS_APP) {
        notify(L"Update available", L"GPU Screen Recorder " + to_wide(update_->version) + L" is out. Click to update.", false, L"update:");
        return;
    }
    ask_about_update();
}

void App::ask_about_update() {
    if(!update_ || update_busy_)
        return;
    const UpdateInfo &u = *update_;
    const std::wstring version = to_wide(u.version);

    // What's new: the commit lines since this version (or the release notes when
    // GitHub couldn't compare the two).
    std::wstring whats_new;
    const int shown = std::min<int>((int)u.changes.size(), 6);
    for(int i = 0; i < shown; ++i)
        whats_new += L"\n• " + to_wide(u.changes[i]);
    const int hidden = (int)u.changes.size() - shown + u.more_changes;
    if(hidden > 0)
        whats_new += L"\n• ...and " + std::to_wstring(hidden) + L" more";
    if(whats_new.empty() && !u.notes.empty())
        whats_new = L"\n" + to_wide(u.notes);
    const std::wstring content = L"Version " + version + L" is available (you have " GSR_VERSION_WSTR L"). "
                                 L"It installs quietly and restarts the app; your settings, videos and Game Bar widget are kept." +
                                 (whats_new.empty() ? std::wstring() : L"\n\nWhat's new:" + whats_new);

    // Changed files, behind the dialog's expander: the first 12 (See changes has
    // them all, with diffs).
    std::wstring files;
    const int file_count = (int)u.files.size() + u.more_files;
    const int listed = std::min<int>((int)u.files.size(), 12);
    for(int i = 0; i < listed; ++i) {
        const ChangedFile &f = u.files[i];
        files += (i ? L"\n" : L"") + to_wide(f.name) + L"   +" + std::to_wstring(f.additions) + L" −" + std::to_wstring(f.deletions) +
                 (f.status == "added" ? L"  (new)" : f.status == "removed" ? L"  (deleted)" : L"");
    }
    if(file_count > listed)
        files += L"\n...and " + std::to_wstring(file_count - listed) + L" more under See changes";
    const std::wstring expand_label = L"Show changed files (" + std::to_wstring(file_count) + L")";

    const TASKDIALOG_BUTTON buttons[] = {
        { 1001, L"Update now" },
        { 1002, L"See changes" },
        { IDCANCEL, L"Not now" },
    };
    TASKDIALOGCONFIG tdc = { sizeof(tdc) };
    tdc.hwndParent = nullptr;
    tdc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_USE_HICON_MAIN;
    tdc.pszWindowTitle = L"GPU Screen Recorder";
    tdc.hMainIcon = icons_[1];
    const std::wstring instruction = L"Update to " + version + L"?";
    tdc.pszMainInstruction = instruction.c_str();
    tdc.pszContent = content.c_str();
    if(!files.empty()) {
        tdc.pszExpandedInformation = files.c_str();
        tdc.pszCollapsedControlText = expand_label.c_str();
        tdc.pszExpandedControlText = L"Hide changed files";
    }
    tdc.pButtons = buttons;
    tdc.cButtons = ARRAYSIZE(buttons);
    tdc.nDefaultButton = 1001;
    tdc.cxWidth = 300; // dialog units: room for file paths
    // Test runs (GSR_TEST_UPDATE): open expanded on the right-most monitor and hand
    // the focus back, so the prompt can be checked without interrupting anyone.
    struct Quiet { bool on; HWND previous; } quiet = { GetEnvironmentVariableW(L"GSR_TEST_UPDATE", nullptr, 0) != 0, GetForegroundWindow() };
    if(quiet.on)
        tdc.dwFlags |= TDF_EXPANDED_BY_DEFAULT;
    tdc.lpCallbackData = (LONG_PTR)&quiet;
    tdc.pfCallback = [](HWND dlg, UINT msg, WPARAM, LPARAM, LONG_PTR data) -> HRESULT {
        if(msg != TDN_CREATED)
            return S_OK;
        const Quiet &q = *(const Quiet*)data;
        if(!q.on) {
            bring_to_front(dlg);
            return S_OK;
        }
        RECT right = {};
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR, HDC, LPRECT r, LPARAM out) -> BOOL {
            if(r->left > ((RECT*)out)->left) *(RECT*)out = *r;
            return TRUE;
        }, (LPARAM)&right);
        SetWindowPos(dlg, nullptr, right.left + 80, right.top + 80, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if(q.previous)
            SetForegroundWindow(q.previous);
        return S_OK;
    };
    // Looked up at runtime: TaskDialog only exists in Common Controls v6 (which the
    // manifest selects). If it's ever missing, fall back to a plain message box
    // instead of failing to start.
    using TaskDialogIndirectFn = HRESULT(WINAPI *)(const TASKDIALOGCONFIG *, int *, int *, BOOL *);
    HMODULE comctl = GetModuleHandleW(L"comctl32.dll");
    if(!comctl)
        comctl = LoadLibraryW(L"comctl32.dll");
    const auto task_dialog = comctl ? (TaskDialogIndirectFn)GetProcAddress(comctl, "TaskDialogIndirect") : nullptr;
    int pressed = 0;
    if(task_dialog) {
        if(FAILED(task_dialog(&tdc, &pressed, nullptr, nullptr)))
            pressed = 0;
    } else {
        pressed = MessageBoxW(nullptr, (instruction + L"\n\n" + content).c_str(), L"GPU Screen Recorder",
                              MB_YESNO | MB_ICONINFORMATION | MB_SETFOREGROUND) == IDYES ? 1001 : 0;
    }
    if(pressed == 1001) {
        install_update();
    } else if(pressed == 1002) {
        // The full changelog with a diff per file, and Update now, in Settings.
        open_settings();
        settings_.show_section("general", "updates");
    } else {
        GSR_INFO("update %s: not now (asked again next launch)", u.version.c_str());
    }
}

void App::install_update() {
    if(!update_ || update_busy_)
        return;
    if(recording_) {
        notify(L"Update waits for your recording", L"Stop the recording, then use Settings > General > Check now.", true);
        return;
    }
    if(GetEnvironmentVariableW(L"GSR_TEST_UPDATE", nullptr, 0)) {
        // Test run against another repo: never download or run its installer.
        GSR_INFO("update %s: GSR_TEST_UPDATE is set, not installing", update_->version.c_str());
        settings_.notice("Test mode: the update isn't installed.");
        return;
    }
    update_busy_ = true;
    settings_.refresh();
    notify(L"Downloading update", L"GPU Screen Recorder " + to_wide(update_->version) + L" is downloading; it installs by itself when done.");
    settings_.notice("Downloading " + update_->version + "...");
    HWND hwnd = hwnd_;
    UpdateInfo info = *update_;
    std::thread([hwnd, info]() {
        std::string error;
        const std::wstring path = download_installer(info, &error);
        PostMessageW(hwnd, WM_UPDATE_DOWNLOADED, 0, (LPARAM)new Event{ !path.empty(), path, 0.0, error });
    }).detach();
}

// After a (silent) update the app is started again by the installer; say so once.
void App::announce_if_updated() {
    wchar_t last[32] = {};
    DWORD size = sizeof(last);
    const bool had = RegGetValueW(HKEY_CURRENT_USER, L"Software\\GSR-Windows", L"LastVersion", RRF_RT_REG_SZ, nullptr, last, &size) == ERROR_SUCCESS;
    if(had && wcscmp(last, GSR_VERSION_WSTR) != 0 && compare_versions(to_utf8(last), GSR_VERSION_STR) < 0) {
        GSR_INFO("updated from %s to " GSR_VERSION_STR, to_utf8(last).c_str());
        notify(L"Updated to " GSR_VERSION_WSTR, L"GPU Screen Recorder is up to date. Settings > About has the version.");
    }
    if(!had || wcscmp(last, GSR_VERSION_WSTR) != 0) {
        HKEY key;
        if(RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\GSR-Windows", 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) == ERROR_SUCCESS) {
            const wchar_t *v = GSR_VERSION_WSTR;
            RegSetValueExW(key, L"LastVersion", 0, REG_SZ, (const BYTE*)v, (DWORD)((wcslen(v) + 1) * sizeof(wchar_t)));
            RegCloseKey(key);
        }
    }
}

// Adds or removes the Game Bar widget in an elevated PowerShell (one UAC
// prompt), off the UI thread; the result comes back as WM_WIDGET_PACKAGE_DONE.
void App::change_gamebar_widget(bool add) {
    if(widget_job_running_)
        return;
    const std::wstring msix = widget_package_file();
    if(add && msix.empty()) {
        settings_.notice("The widget package (widget\\GsrWidget.msix) is missing next to the app. Reinstall to get it.");
        return;
    }
    // Add: install or update in place, closing a running widget. Remove: stop the
    // widget first, since Windows waits for a running app before removing its package.
    std::wstring script = L"$ErrorActionPreference='Stop'; try { ";
    if(add)
        script += L"Add-AppxPackage -Path '" + msix + L"' -AllowUnsigned -ForceApplicationShutdown -ForceUpdateFromAnyVersion; ";
    else
        script += L"Stop-Process -Name GsrWidget -Force -ErrorAction SilentlyContinue; "
                  L"Get-AppxPackage -AllUsers GSR.GameBarWidget | ForEach-Object { Remove-AppxPackage -Package $_.PackageFullName -AllUsers }; ";
    script += L"exit 0 } catch { exit 1 }";
    const std::wstring params = L"-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -Command \"" + script + L"\"";

    widget_job_running_ = true;
    settings_.notice(add ? "Adding the widget: approve the Windows prompt..." : "Removing the widget: approve the Windows prompt...");
    HWND hwnd = hwnd_;
    std::thread([hwnd, add, params]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE); // ShellExecuteEx wants COM
        SHELLEXECUTEINFOW sei = { sizeof(sei) };
        sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
        sei.lpVerb = L"runas";
        sei.lpFile = L"powershell.exe";
        sei.lpParameters = params.c_str();
        sei.nShow = SW_HIDE;
        LPARAM result = 1;
        if(ShellExecuteExW(&sei)) {
            WaitForSingleObject(sei.hProcess, 120000);
            DWORD code = 1;
            GetExitCodeProcess(sei.hProcess, &code);
            CloseHandle(sei.hProcess);
            result = code == 0 ? 0 : 1;
        } else if(GetLastError() == ERROR_CANCELLED) {
            result = 2;
        }
        PostMessageW(hwnd, WM_WIDGET_PACKAGE_DONE, add ? 1 : 0, result);
        CoUninitialize();
    }).detach();
}

// The update Settings > General > Updates shows: version, commit lines and the
// changed files with the start of their diffs. null when there's none.
std::string App::update_json() {
    if(!update_)
        return "null";
    const UpdateInfo &u = *update_;
    std::string changes, files;
    for(const std::string &c : u.changes)
        changes += (changes.empty() ? "" : ",") + json_string(c);
    for(const ChangedFile &f : u.files)
        files += std::string(files.empty() ? "" : ",") + "{\"name\":" + json_string(f.name) + ",\"status\":" + json_string(f.status) +
                 ",\"add\":" + std::to_string(f.additions) + ",\"del\":" + std::to_string(f.deletions) +
                 ",\"patch\":" + json_string(f.patch) + ",\"cut\":" + (f.patch_cut ? "true" : "false") + "}";
    return "{\"version\":" + json_string(u.version) + ",\"busy\":" + (update_busy_ ? "true" : "false") +
           ",\"notes\":" + json_string(u.changes.empty() ? u.notes : "") +
           ",\"changes\":[" + changes + "],\"moreChanges\":" + std::to_string(u.more_changes) +
           ",\"files\":[" + files + "],\"moreFiles\":" + std::to_string(u.more_files) +
           ",\"hasLink\":" + (!u.compare_url.empty() || !u.page_url.empty() ? "true" : "false") + "}";
}

std::string App::settings_state_json() {
    auto list = [](const std::vector<std::string> &items) {
        std::string s = "[";
        for(size_t i = 0; i < items.size(); ++i)
            s += (i ? "," : "") + json_string(items[i]);
        return s + "]";
    };

    std::string values = "{";
    bool first = true;
    for(const auto &[key, value] : read_config_values(config_path())) {
        values += (first ? "" : ",") + json_string(key) + ":" + json_string(value);
        first = false;
    }
    values += "}";

    std::string monitors = "[";
    std::string gpu;
    first = true;
    for(const MonitorInfo &m : enumerate_monitors()) {
        const std::string name = to_utf8(m.device_name);
        const size_t digits = name.find_first_of("0123456789");
        const std::string number = digits == std::string::npos ? name : name.substr(digits);
        char label[160];
        snprintf(label, sizeof(label), "Display %s  \xC2\xB7  %ld \xC3\x97 %ld%s", number.c_str(), m.rect.right - m.rect.left, m.rect.bottom - m.rect.top,
                 m.primary ? "  \xC2\xB7  primary" : "");
        monitors += std::string(first ? "" : ",") + "{\"value\":" + json_string(name) + ",\"label\":" + json_string(label) + "}";
        first = false;
        if(gpu.empty())
            gpu = to_utf8(m.adapter_name);
    }
    monitors += "]";

    // AV1 encoding arrived with NVIDIA's RTX 40 series (Ada) and AMD's RDNA 3
    // (Radeon RX 7000, Radeon 700M/800M graphics) and later.
    auto has = [&](const char *s) { return gpu.find(s) != std::string::npos; };
    const bool av1 = has("RTX 40") || has("RTX 50") || has("RTX 60") || has("Ada") ||
                     has("RX 7") || has("RX 9") || has("Radeon 7") || has("Radeon 8") || has("Radeon PRO W7");

    MEMORYSTATUSEX mem = { sizeof(mem) };
    GlobalMemoryStatusEx(&mem);

    return "{\"values\":" + values +
           ",\"defaultFolder\":" + json_string(to_utf8(videos_dir() + L"\\GPU Screen Recorder")) +
           ",\"defaultReplayFolder\":" + json_string(to_utf8(local_app_data_dir() + L"\\ReplayBuffer")) +
           ",\"monitors\":" + monitors +
           ",\"outputs\":" + list(list_audio_devices(true)) +
           ",\"inputs\":" + list(list_audio_devices(false)) +
           ",\"apps\":" + list(list_audio_apps()) +
           ",\"autostart\":" + (autostart_enabled() ? "true" : "false") +
           ",\"recording\":" + (recording_ ? "true" : "false") +
           ",\"gpu\":" + json_string(gpu) +
           ",\"av1\":" + (av1 ? "true" : "false") +
           ",\"ramGb\":" + std::to_string((mem.ullTotalPhys + (1ull << 29)) >> 30) +
           ",\"gamebar\":{\"installed\":" + (widget_package_installed() ? "true" : "false") +
               ",\"packageFound\":" + (widget_package_file().empty() ? "false" : "true") +
               ",\"windows11\":" + (windows_build() >= 22000 ? "true" : "false") + "}" +
           ",\"updatesConfigured\":" + (update_check_configured() ? "true" : "false") +
           ",\"update\":" + update_json() +
           ",\"version\":\"" GSR_VERSION_STR "\"}";
}

// Saves what the settings page sent and applies it. Only settings that change
// the capture session restart it (which clears the replay buffer).
std::string App::apply_settings(const std::string &ini) {
    std::map<std::string, std::string> values;
    size_t start = 0;
    while(start < ini.size()) {
        size_t end = ini.find('\n', start);
        if(end == std::string::npos)
            end = ini.size();
        const std::string line = ini.substr(start, end - start);
        const size_t eq = line.find('=');
        if(eq != std::string::npos)
            values[line.substr(0, eq)] = line.substr(eq + 1);
        start = end + 1;
    }

    const auto before = read_config_values(config_path());
    if(!save_config_values(config_path(), values)) {
        GSR_ERROR("settings: could not write %s", to_utf8(config_path()).c_str());
        return "Could not write config.ini (see the log).";
    }
    const auto after = read_config_values(config_path());
    GSR_INFO("settings: saved from the settings window");

    bool session_change = false;
    for(const auto &[key, value] : after) {
        const bool session_key = key.rfind("capture.", 0) == 0 || key.rfind("video.", 0) == 0 || key.rfind("audio.", 0) == 0 ||
                                 key.rfind("replay.", 0) == 0 || key == "general.container";
        auto it = before.find(key);
        if(session_key && (it == before.end() || it->second != value))
            session_change = true;
    }
    for(const auto &[key, value] : before)
        if(after.find(key) == after.end() && key.rfind("audio.track", 0) == 0)
            session_change = true; // a track was removed

    unregister_hotkeys();
    if(!session_change || !session_) {
        load_settings();
        register_hotkeys();
        update_tray();
        return "Saved and applied.";
    }
    if(recording_) {
        load_settings();
        register_hotkeys();
        restart_after_recording_ = true;
        return "Saved. Capture changes apply when the recording stops.";
    }
    const bool was_replay = replay_on_;
    restart_session(L"Settings saved", false);
    register_hotkeys();
    return was_replay ? "Saved and applied. Instant Replay restarted, so the old buffer was cleared." : "Saved and applied.";
}

void App::show_menu() {
    auto label = [](const wchar_t *text, const Hotkey &hk) {
        std::wstring s = text;
        if(hk.vk) s += L"\t" + to_wide(hk.text);
        return s;
    };
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | (replay_active() ? MF_CHECKED : 0), ID_REPLAY_TOGGLE,
                label(replay_wanted_ && !replay_on_ ? L"Instant Replay (waiting to start)" : L"Instant Replay", config_.hk_toggle_replay).c_str());
    const UINT replay_flags = replay_on_ ? 0 : MF_GRAYED;
    AppendMenuW(menu, MF_STRING | replay_flags, ID_SAVE_REPLAY, label(L"Save replay", config_.hk_save_replay).c_str());
    if(config_.replay_seconds >= 60)
        AppendMenuW(menu, MF_STRING | replay_flags, ID_SAVE_1MIN, label(L"Save last minute", config_.hk_save_replay_1min).c_str());
    if(config_.replay_seconds >= 600)
        AppendMenuW(menu, MF_STRING | replay_flags, ID_SAVE_10MIN, label(L"Save last 10 minutes", config_.hk_save_replay_10min).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_RECORD_TOGGLE, label(recording_ ? L"Stop recording" : L"Start recording", config_.hk_toggle_record).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    HMENU audio_menu = build_audio_menu();
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)audio_menu, L"Audio tracks");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_OPEN_FOLDER, L"Open videos folder");
    AppendMenuW(menu, MF_STRING, ID_SETTINGS, L"Settings\x2026");
    AppendMenuW(menu, MF_STRING, ID_OPEN_SETTINGS, L"Edit config file");
    AppendMenuW(menu, MF_STRING, ID_RELOAD, L"Reload settings");
    AppendMenuW(menu, MF_STRING, ID_OPEN_LOG, L"Open log");
    AppendMenuW(menu, MF_STRING | (previous_log_path().empty() ? MF_GRAYED : 0), ID_OPEN_PREVIOUS_LOG, L"Open previous launch's log");
    AppendMenuW(menu, MF_STRING | (autostart_enabled() ? MF_CHECKED : 0), ID_AUTOSTART, L"Start with Windows");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_EXIT, L"Exit");
    SetMenuDefaultItem(menu, ID_SAVE_REPLAY, FALSE);

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_); // so the menu closes when clicking elsewhere
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

LRESULT App::handle(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if(msg == taskbar_created_msg_ && taskbar_created_msg_ != 0) {
        // Explorer restarted: put the icon back.
        add_tray_icon();
        update_tray();
        return 0;
    }

    switch(msg) {
        case WM_HOTKEY:
            switch(wp) {
                case HK_SAVE:          save_replay(config_.replay_seconds); break;
                case HK_SAVE_1MIN:     save_replay(60); break;
                case HK_SAVE_10MIN:    save_replay(600); break;
                case HK_TOGGLE_REPLAY:
                    set_replay(!replay_active());
                    if(replay_on_ || !replay_wanted_) { // waiting to start has its own notification
                        notify(L"Instant Replay", replay_on_ ? L"On" : L"Off");
                        if(config_.sounds) play(replay_on_ ? sound_start() : sound_stop());
                    }
                    break;
                case HK_TOGGLE_RECORD: toggle_record(); break;
            }
            return 0;

        case WM_COMMAND_FROM_INSTANCE:
            switch(wp) {
                case CMD_SAVE_REPLAY:       save_replay(config_.replay_seconds); break;
                case CMD_SAVE_REPLAY_1MIN:  save_replay(60); break;
                case CMD_SAVE_REPLAY_10MIN: save_replay(600); break;
                case CMD_TOGGLE_REPLAY:     set_replay(!replay_active()); break;
                case CMD_TOGGLE_RECORD:     toggle_record(); break;
                case CMD_QUIT:              GSR_INFO("quit asked for by another copy (--quit)"); DestroyWindow(hwnd); break;
                case CMD_SETTINGS:          open_settings(); break;
                case CMD_SHOW_LAST:         if(!last_saved_.empty()) show_in_folder(last_saved_); else open_thing("folder"); break;
                case CMD_ALREADY_RUNNING:   notify(L"GPU Screen Recorder", L"Already running in the tray."); break;
            }
            return 0;

        case WM_REPLAY_SAVED: {
            std::unique_ptr<Event> e((Event*)lp);
            saving_replay_ = false;
            last_saved_ms_ = unix_ms();
            last_saved_ = e->ok ? e->path : L"";
            last_error_ = e->ok ? "" : "Replay not saved (see the log)";
            write_widget_status();
            if(e->ok) {
                if(config_.sounds) play(sound_saved());
                wchar_t secs[32];
                swprintf(secs, 32, L"%.0f s", e->seconds);
                notify(L"Replay saved (" + std::wstring(secs) + L")", e->path + L"\nClick to show it in its folder.", false, e->path);
            } else {
                notify(L"Replay not saved", L"Click to open the log.", true, log_path());
            }
            return 0;
        }

        case WM_RECORDING_STOPPED: {
            std::unique_ptr<Event> e((Event*)lp);
            last_saved_ms_ = unix_ms();
            last_saved_ = e->ok ? e->path : L"";
            last_error_ = e->ok ? "" : "Recording failed (see the log)";
            write_widget_status();
            if(e->ok) {
                if(config_.sounds) play(sound_stop());
                notify(L"Recording saved", e->path + L"\nClick to show it in its folder.", false, e->path);
            } else {
                notify(L"Recording failed", L"Click to open the log.", true, log_path());
            }
            return 0;
        }

        case WM_WIDGET_PACKAGE_DONE: {
            widget_job_running_ = false;
            const bool add = wp != 0;
            const char *message =
                lp == 2 ? "Cancelled at the Windows prompt; nothing changed." :
                lp == 1 ? (add ? "Couldn't add the widget (see the log)." : "Couldn't remove the widget (see the log).") :
                add ? "Widget added. Press Win+G to find it (Widget menu if it isn't shown)." : "Widget removed from Game Bar.";
            GSR_INFO("Game Bar widget %s: %s", add ? "add" : "remove", message);
            if(lp == 0 && !add)
                widget_dir_.clear(); // its folder is gone with the package
            settings_.refresh();
            settings_.notice(message);
            return 0;
        }

        case WM_SESSION_FATAL: {
            std::unique_ptr<Event> e((Event*)lp);
            const bool was_replay = replay_active();
            const bool was_recording = recording_;
            GSR_ERROR("session stopped: %s", e->message.c_str());
            session_.reset();
            replay_on_ = recording_ = false;
            recording_since_ms_ = 0;
            if(was_replay) {
                // Bring Instant Replay back by itself (a manual recording isn't restarted:
                // that would quietly start a new file).
                replay_wanted_ = true;
                replay_failure_noticed_ = true; // this notification counts as the notice
                replay_retry_at_ = clock_seconds() + 3.0;
            }
            update_tray();
            // At most one of these a minute, in case it keeps failing right after starting.
            if(clock_seconds() - last_fatal_notice_ > 60.0) {
                last_fatal_notice_ = clock_seconds();
                std::wstring text = to_wide(e->message);
                if(was_replay) text += L"\nInstant Replay will restart by itself.";
                notify(was_recording ? L"Recording stopped" : L"Instant Replay stopped", text, true, log_path());
            }
            return 0;
        }

        case WM_TRAY:
            switch(LOWORD(lp)) {
                case WM_RBUTTONUP:
                case WM_CONTEXTMENU:
                    show_menu();
                    break;
                case NIN_SELECT:       // left click on the tray icon
                case NIN_KEYSELECT:    // Enter / Space with the icon focused
                case WM_LBUTTONDBLCLK: // a double click starts as a click anyway
                    open_settings();
                    break;
                case NIN_BALLOONUSERCLICK: // the notification itself was clicked
                    if(notify_click_path_ == L"update:") {
                        ask_about_update(); // "update available" notification shown during a game
                    } else if(!notify_click_path_.empty()) {
                        if(notify_click_path_.size() > 4 && _wcsicmp(notify_click_path_.c_str() + notify_click_path_.size() - 4, L".log") == 0)
                            ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + notify_click_path_ + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
                        else
                            show_in_folder(notify_click_path_);
                    }
                    break;
            }
            return 0;

        case WM_COMMAND:
            switch(LOWORD(wp)) {
                case ID_REPLAY_TOGGLE: set_replay(!replay_active()); break;
                case ID_SAVE_REPLAY:   save_replay(config_.replay_seconds); break;
                case ID_SAVE_1MIN:     save_replay(60); break;
                case ID_SAVE_10MIN:    save_replay(600); break;
                case ID_RECORD_TOGGLE: toggle_record(); break;
                case ID_OPEN_FOLDER:
                    create_directories(config_.output_folder);
                    ShellExecuteW(nullptr, L"open", config_.output_folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    break;
                case ID_SETTINGS: open_settings(); break;
                case ID_OPEN_SETTINGS:
                    ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + config_path() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
                    break;
                case ID_OPEN_LOG:
                    ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + log_path() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
                    break;
                case ID_OPEN_PREVIOUS_LOG:
                    if(!previous_log_path().empty())
                        ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + previous_log_path() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
                    break;
                case ID_RELOAD:
                    if(restart_session(L"Settings reloaded")) {
                        unregister_hotkeys();
                        register_hotkeys();
                    }
                    break;
                case ID_AUDIO_MIX:
                    if(recording_) { notify(L"Audio not changed", L"Stop the recording first.", true); break; }
                    config_.audio_mix_track = !config_.audio_mix_track;
                    apply_audio_change();
                    break;
                case ID_AUDIO_EXCLUDE: toggle_audio_exclude(); break;
                case ID_AUTOSTART: set_autostart(!autostart_enabled()); break;
                case ID_EXIT: GSR_INFO("Exit chosen in the tray menu"); DestroyWindow(hwnd); break;
                default: {
                    const size_t index = (size_t)LOWORD(wp) - ID_AUDIO_BASE;
                    if(LOWORD(wp) >= ID_AUDIO_BASE && index < menu_audio_sources_.size())
                        toggle_audio_source(menu_audio_sources_[index]);
                    break;
                }
            }
            return 0;

        case WM_TIMER:
            if(wp == 2) { // one-shot, a few seconds after launch
                KillTimer(hwnd, 2);
                start_update_check(false);
                return 0;
            }
            widget_tick();
            retry_replay_if_due();
            if(static double fatal_at = -1.0; fatal_at != 0.0 && replay_on_) {
                if(fatal_at < 0.0) {
                    const int after = env_int(L"GSR_TEST_FATAL_AFTER");
                    fatal_at = after > 0 ? clock_seconds() + after : 0.0;
                } else if(clock_seconds() >= fatal_at) {
                    fatal_at = 0.0; // once
                    PostMessageW(hwnd, WM_SESSION_FATAL, 0, (LPARAM)new Event{ false, L"", 0.0, "test: session error (GSR_TEST_FATAL_AFTER)" });
                }
            }
            if(!tray_added_ && clock_seconds() >= next_tray_try_) {
                add_tray_icon();
                if(tray_added_)
                    update_tray();
            }
            if(++overlay_ticks_ % 4 == 0) // once a second
                update_overlay();
            return 0;

        case WM_UPDATE_CHECKED:
            on_update_checked(std::unique_ptr<UpdateInfo>((UpdateInfo*)lp), wp != 0);
            return 0;

        case WM_UPDATE_DOWNLOADED: {
            std::unique_ptr<Event> e((Event*)lp);
            update_busy_ = false;
            settings_.refresh();
            if(!e->ok) {
                notify(L"Update not installed", to_wide(e->message), true);
                settings_.notice("Update failed: " + e->message);
                return 0;
            }
            // Silent install; the installer closes this app, updates, and starts it again.
            SHELLEXECUTEINFOW sei = { sizeof(sei) };
            sei.fMask = SEE_MASK_NOASYNC;
            sei.lpVerb = L"open";
            sei.lpFile = e->path.c_str();
            sei.lpParameters = L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /RELAUNCH=1";
            sei.nShow = SW_SHOWNORMAL;
            if(!ShellExecuteExW(&sei)) {
                const bool cancelled = GetLastError() == ERROR_CANCELLED;
                notify(cancelled ? L"Update cancelled" : L"Update not installed",
                       cancelled ? L"Windows' permission prompt was declined. The next launch will offer it again." : L"The installer couldn't be started.", !cancelled);
                settings_.notice(cancelled ? "Update cancelled at the Windows prompt." : "The installer couldn't be started.");
            } else {
                GSR_INFO("update: installer started silently");
            }
            return 0;
        }

        case WM_ENDSESSION:
            // Sign-out, shutdown, or an installer closing us (ENDSESSION_CLOSEAPP).
            // Windows ends the process once this returns, so finish files now.
            if(wp) {
                GSR_INFO("%s", (lp & ENDSESSION_CLOSEAPP) ? "closed by an installer or updater" : "Windows is signing out or shutting down");
                DestroyWindow(hwnd);
            }
            return 0;

        case WM_DESTROY:
            // A log that ends without this line means the app was killed or crashed.
            GSR_INFO("shutting down");
            KillTimer(hwnd, 1);
            settings_.close(); // while messages still flow; WebView2 needs them to shut down
            overlay_.destroy();
            if(!widget_dir_.empty())
                DeleteFileW((widget_dir_ + L"\\status.ini").c_str()); // widget shows "not running" at once
            unregister_hotkeys();
            session_.reset(); // finishes any recording
            Shell_NotifyIconW(NIM_DELETE, &nid_);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int App::run(HINSTANCE instance, bool open_settings_at_start) {
    load_settings();
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = instance;
    wc.lpszClassName = kWindowClass;
    RegisterClassExW(&wc);
    instance_ = instance;
    hwnd_ = CreateWindowExW(0, kWindowClass, L"GPU Screen Recorder", 0, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    if(!hwnd_) {
        GSR_ERROR("could not create the app's window (error %lu); exiting", GetLastError());
        return 1;
    }
    taskbar_created_msg_ = RegisterWindowMessageW(L"TaskbarCreated");

    icons_[0] = make_dot_icon(RGB(140, 140, 140), false);
    icons_[1] = make_dot_icon(RGB(118, 185, 0), true);   // green: Instant Replay on
    icons_[2] = make_dot_icon(RGB(230, 40, 40), true);   // red: recording

    nid_.cbSize = sizeof(nid_);
    nid_.hWnd = hwnd_;
    nid_.uID = 1;
    nid_.uCallbackMessage = WM_TRAY;
    nid_.hIcon = icons_[0];
    wcscpy_s(nid_.szTip, L"GPU Screen Recorder");
    add_tray_icon();

    if(g_side_by_side) {
        GSR_INFO("side-by-side test copy: no hotkeys, widget link, link handler, update check or overlay");
    } else {
        register_hotkeys();
        register_url_protocol();
    }
    if(config_.replay_on_launch)
        set_replay(true);
    update_tray();
    SetTimer(hwnd_, 1, 250, nullptr); // Game Bar widget link
    widget_tick();
    if(!g_side_by_side)
        announce_if_updated();
    if(!g_side_by_side && config_.check_updates && update_check_configured())
        SetTimer(hwnd_, 2, 8000, nullptr); // update check, once, after startup settles
    if(open_settings_at_start) // started by the Start menu "Settings" shortcut
        open_settings();

    MSG msg;
    while(GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    for(HICON i : icons_)
        DestroyIcon(i);
    return 0;
}

// ---------------------------------------------------------------------------
// Command-line modes
// ---------------------------------------------------------------------------

void attach_console() {
    // Output already going to a file or pipe (gsr-win.exe --list > out.txt): keep it there.
    const DWORD type = GetFileType(GetStdHandle(STD_OUTPUT_HANDLE));
    if(type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE) {
        log_to_stdout(true);
        return;
    }
    if(AttachConsole(ATTACH_PARENT_PROCESS) || AllocConsole()) {
        FILE *f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stdout);
        freopen_s(&f, "CONOUT$", "w", stderr);
    }
    log_to_stdout(true);
}

// --update-test <owner/repo> <version>: the update check and changelog as if this
// were <version>, printed.
// --overlay-test <seconds> [monitor]: the status icon as configured, on |monitor|
// (default: the right-most one): Instant Replay for the first half, then recording.
int run_overlay_test(HINSTANCE instance, int seconds, const std::string &monitor_setting) {
    const Config config = load_config(config_path());
    HMONITOR monitor = nullptr;
    MonitorInfo found;
    if(!monitor_setting.empty() && find_monitor(monitor_setting, found)) {
        monitor = found.monitor;
    } else {
        LONG best = LONG_MIN;
        for(const MonitorInfo &m : enumerate_monitors())
            if(m.rect.left > best) { best = m.rect.left; monitor = m.monitor; }
    }
    StatusOverlay overlay;
    const ULONGLONG end = GetTickCount64() + (ULONGLONG)std::max(seconds, 1) * 1000;
    const ULONGLONG half = GetTickCount64() + (ULONGLONG)std::max(seconds, 1) * 500;
    while(GetTickCount64() < end) {
        const OverlayState state = GetTickCount64() < half ? OverlayState::Replay : OverlayState::Recording;
        overlay.update(instance, state, monitor, config);
        MSG msg;
        while(PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(50);
    }
    printf("overlay shown for %d s\n", seconds);
    return 0;
}

int run_update_test(const std::string &repo, const std::string &current) {
    const UpdateInfo u = check_for_update_from(repo, current);
    if(!u.error.empty()) {
        printf("error: %s\n", u.error.c_str());
        return 1;
    }
    printf("latest %s, available %s, installer %s (%llu bytes)\ncompare %s\n", u.version.c_str(), u.available ? "yes" : "no",
           u.installer_url.c_str(), (unsigned long long)u.installer_size, u.compare_url.c_str());
    printf("changes (%zu + %d more):\n", u.changes.size(), u.more_changes);
    for(const std::string &c : u.changes)
        printf("  - %s\n", c.c_str());
    printf("files (%zu + %d more):\n", u.files.size(), u.more_files);
    for(const ChangedFile &f : u.files)
        printf("  %-9s %s +%d -%d, diff %zu bytes%s\n", f.status.c_str(), f.name.c_str(), f.additions, f.deletions, f.patch.size(), f.patch_cut ? " (cut)" : "");
    if(u.changes.empty())
        printf("notes:\n%s\n", u.notes.c_str());
    return 0;
}

int run_list() {
    for(const MonitorInfo &m : enumerate_monitors())
        GSR_INFO("monitor %s %ldx%ld at %ld,%ld on %s%s", to_utf8(m.device_name).c_str(), m.rect.right - m.rect.left, m.rect.bottom - m.rect.top,
                 m.rect.left, m.rect.top, to_utf8(m.adapter_name).c_str(), m.primary ? " (primary)" : "");
    log_audio_devices();
    return 0;
}

int run_record_test(const Config &config, double seconds, const std::wstring &path) {
    Recorder recorder;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    RecorderCallbacks cb;
    cb.recording_stopped = [&](bool success, const std::wstring &) { ok = success; SetEvent(done); };
    std::string error;
    if(!recorder.start(config, cb, &error))
        return 2;
    if(!recorder.start_recording(path))
        return 3;
    sleep_until(clock_seconds() + seconds);
    recorder.stop_recording();
    WaitForSingleObject(done, 30000);
    recorder.stop();
    GSR_INFO("record test: %s", ok ? "ok" : "FAILED");
    return ok ? 0 : 4;
}

int run_replay_test(const Config &config, double warm, int save_seconds, const std::wstring &dir) {
    Recorder recorder;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    RecorderCallbacks cb;
    cb.replay_saved = [&](bool success, const std::wstring &path, double secs) {
        ok = success;
        GSR_INFO("replay test: saved %.1f s to %s", secs, to_utf8(path).c_str());
        SetEvent(done);
    };
    std::string error;
    if(!recorder.start(config, cb, &error))
        return 2;
    recorder.set_replay_enabled(true);
    sleep_until(clock_seconds() + warm);
    create_directories(dir);
    if(!recorder.save_replay(save_seconds, dir + L"\\Replay_" + timestamp_for_filename() + L"." + to_wide(config.container)))
        return 3;
    WaitForSingleObject(done, 60000);
    recorder.stop();
    return ok ? 0 : 4;
}

bool forward_to_running_instance(WPARAM command) {
    HWND existing = FindWindowW(kWindowClass, nullptr);
    if(!existing)
        return false;
    // We were started by a click (widget, link), so Windows lets us take the
    // foreground; hand that right to the running app so its window can come forward.
    DWORD pid = 0;
    GetWindowThreadProcessId(existing, &pid);
    AllowSetForegroundWindow(pid);
    PostMessageW(existing, WM_COMMAND_FROM_INSTANCE, command, 0);
    return true;
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    // Desktop Duplication needs per-monitor DPI awareness.
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    timeBeginPeriod(1);
    av_log_set_level(AV_LOG_ERROR); // FFmpeg chatter off; our own log has the details

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const std::wstring arg1 = argc > 1 ? argv[1] : L"";

    g_side_by_side = GetEnvironmentVariableW(L"GSR_TEST_SIDE_BY_SIDE", nullptr, 0) != 0;
    if(g_side_by_side) {
        kWindowClass = L"GSRWindowsTrayWindowSideBySide";
        kMutexName = L"Local\\GSRWindowsSingleInstanceSideBySide";
    }

    const struct { const wchar_t *flag; Command cmd; } forwards[] = {
        { L"--save-replay", CMD_SAVE_REPLAY }, { L"--save-replay-1min", CMD_SAVE_REPLAY_1MIN },
        { L"--save-replay-10min", CMD_SAVE_REPLAY_10MIN }, { L"--toggle-replay", CMD_TOGGLE_REPLAY },
        { L"--toggle-record", CMD_TOGGLE_RECORD }, { L"--quit", CMD_QUIT }, { L"--settings", CMD_SETTINGS },
    };
    bool open_settings_at_start = false;
    bool tray_only = false;

    // gsrwin:<command> links (registered by the app, used by the Game Bar widget).
    if(arg1.rfind(L"gsrwin:", 0) == 0) {
        std::wstring cmd = arg1.substr(7);
        while(!cmd.empty() && cmd.back() == L'/')
            cmd.pop_back();
        const struct { const wchar_t *name; Command cmd; } links[] = {
            { L"save-replay", CMD_SAVE_REPLAY }, { L"save-replay-1min", CMD_SAVE_REPLAY_1MIN },
            { L"toggle-replay", CMD_TOGGLE_REPLAY }, { L"toggle-record", CMD_TOGGLE_RECORD }, { L"settings", CMD_SETTINGS }, { L"show-last", CMD_SHOW_LAST },
        };
        for(const auto &l : links)
            if(cmd == l.name && forward_to_running_instance(l.cmd))
                return 0;
        if(FindWindowW(kWindowClass, nullptr))
            return 0; // "start" while already running: nothing to do
        // Not running: fall through and start normally (quietly, unless it asked for settings).
        open_settings_at_start = cmd == L"settings";
        tray_only = !open_settings_at_start;
    }

    // Plain launch (desktop icon, Start menu): show Settings. Already running?
    // Ask that copy to show it. --tray (sign-in autostart) stays quiet.
    if(arg1.empty()) {
        if(forward_to_running_instance(CMD_SETTINGS))
            return 0;
        open_settings_at_start = true;
    } else if(arg1 == L"--tray") {
        tray_only = true;
    }

    for(const auto &f : forwards) {
        if(arg1 == f.flag) {
            if(forward_to_running_instance(f.cmd))
                return 0;
            if(f.cmd == CMD_SETTINGS) { // not running: start, then open the window
                open_settings_at_start = true;
                break;
            }
            attach_console();
            fprintf(stderr, "GPU Screen Recorder is not running.\n");
            return 1;
        }
    }

    const std::wstring data_dir = app_data_dir();
    const bool test_mode = arg1 == L"--record" || arg1 == L"--replay-test" || arg1 == L"--list" || arg1 == L"--update-test" ||
                           arg1 == L"--overlay-test";

    // One app at a time (test modes run beside it). Checked before the log is
    // touched, so a second copy can't move the running one's log aside.
    HANDLE mutex = nullptr;
    if(!test_mode) {
        mutex = CreateMutexW(nullptr, TRUE, kMutexName);
        if(GetLastError() == ERROR_ALREADY_EXISTS) {
            // Started at the same moment as another copy: let that one show Settings.
            if(!tray_only)
                forward_to_running_instance(CMD_SETTINGS);
            return 0;
        }
    }

    log_open(data_dir + (test_mode ? L"\\gsr-test.log" : g_side_by_side ? L"\\gsr-sbs.log" : L"\\gsr.log"), !test_mode);
    if(test_mode)
        attach_console();
    GSR_INFO("GPU Screen Recorder for Windows " GSR_VERSION_STR " (port of dec05eba's GPU Screen Recorder r1550)");
    if(!test_mode) // how and when: an autostart right after sign-in is a hard moment
        GSR_INFO("started %s, %llu s after Windows started", arg1.empty() ? "by hand" : to_utf8(arg1).c_str(), GetTickCount64() / 1000);
    prepare_ffmpeg(); // before anything from libavcodec / libavformat

    if(arg1 == L"--list")
        return run_list();
    if(arg1 == L"--overlay-test" && argc >= 3)
        return run_overlay_test(instance, _wtoi(argv[2]), argc >= 4 ? to_utf8(argv[3]) : "");
    if(arg1 == L"--update-test" && argc >= 4)
        return run_update_test(to_utf8(argv[2]), to_utf8(argv[3]));

    Config config = load_config(config_path());
    // Test modes: optional monitor override as the last argument.
    if(arg1 == L"--record" && argc >= 5) config.monitor = to_utf8(argv[4]);
    if(arg1 == L"--replay-test" && argc >= 6) config.monitor = to_utf8(argv[5]);
    // ...and an audio override after it: tracks split by ';', sources in a track by '|'
    // (e.g. "default_output;default_input" = two tracks).
    const int audio_arg = arg1 == L"--record" ? 5 : 6;
    if(test_mode && argc > audio_arg) {
        config.audio_tracks.clear();
        std::string spec = to_utf8(argv[audio_arg]);
        size_t start = 0;
        while(start <= spec.size()) {
            const size_t end = std::min(spec.find(';', start), spec.size());
            AudioTrackConfig track;
            std::string part = spec.substr(start, end - start);
            size_t s = 0;
            while(s <= part.size()) {
                const size_t e = std::min(part.find('|', s), part.size());
                if(e > s) track.sources.push_back(part.substr(s, e - s));
                s = e + 1;
            }
            if(!track.sources.empty()) config.audio_tracks.push_back(track);
            start = end + 1;
        }
    }
    // Test modes: GSR_TEST_REPLAY_DISK=<folder> puts the replay buffer on disk there.
    if(test_mode) {
        wchar_t disk_folder[MAX_PATH] = {};
        if(GetEnvironmentVariableW(L"GSR_TEST_REPLAY_DISK", disk_folder, MAX_PATH)) {
            config.replay_on_disk = true;
            config.replay_folder = disk_folder;
        }
    }
    if(arg1 == L"--record" && argc >= 4)
        return run_record_test(config, _wtof(argv[2]), argv[3]);
    if(arg1 == L"--replay-test" && argc >= 5)
        return run_replay_test(config, _wtof(argv[2]), _wtoi(argv[3]), argv[4]);

    App app;
    g_app = &app;
    const int result = app.run(instance, open_settings_at_start);
    g_app = nullptr;
    if(mutex)
        CloseHandle(mutex);
    timeEndPeriod(1);
    return result;
}
