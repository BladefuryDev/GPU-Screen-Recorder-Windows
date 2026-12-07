#include "util.h"

#include <shlobj.h>
#include <psapi.h>
#include <cstdio>
#include <mutex>
#include <vector>
#include <algorithm>

extern "C" {
#include <libavutil/error.h>
}

#pragma comment(lib, "version.lib")

namespace gsr {

// ---------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------

static std::mutex g_log_mutex;
static FILE *g_log_file = nullptr;
static bool g_log_stdout = false;

static std::wstring g_log_path;
static std::wstring g_previous_log_path;

// gsr.log -> gsr-previous.log
static std::wstring with_suffix(const std::wstring &path, const wchar_t *suffix) {
    const size_t slash = path.find_last_of(L"\\/");
    const size_t dot = path.find_last_of(L'.');
    if(dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash))
        return path + suffix;
    return path.substr(0, dot) + suffix + path.substr(dot);
}

// Opens |path| fresh. With |keep_previous| the last run's log is first moved to
// gsr-previous.log, so a launch that went wrong can still be read after the app
// is started again. Other writers stay locked out (a second copy of the app
// mustn't wipe the running one's log; the move fails too while it's open), and a
// program that briefly has the file open (search indexer, a scanner at sign-in)
// gets 2 s of retries before this falls back to gsr-2.log / gsr-3.log next to it.
void log_open(const std::wstring &path, bool keep_previous) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if(g_log_file)
        fclose(g_log_file);
    g_log_file = nullptr;
    g_log_path.clear();
    g_previous_log_path.clear();
    if(keep_previous) {
        g_previous_log_path = with_suffix(path, L"-previous");
        MoveFileExW(path.c_str(), g_previous_log_path.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    for(int attempt = 0; attempt < 20 && !g_log_file; ++attempt) {
        if(attempt)
            Sleep(100);
        g_log_file = _wfsopen(path.c_str(), L"w", _SH_DENYWR);
    }
    std::wstring opened = path;
    for(int n = 2; n <= 3 && !g_log_file; ++n) {
        opened = with_suffix(path, (L"-" + std::to_wstring(n)).c_str());
        g_log_file = _wfsopen(opened.c_str(), L"w", _SH_DENYWR);
    }
    if(!g_log_file) {
        OutputDebugStringW((L"gsr-win: no log file could be opened at " + path + L"\n").c_str());
        return;
    }
    g_log_path = opened;
    if(opened != path) {
        const std::string note = "(" + to_utf8(path) + " was in use by another program, so this run logs here)\n";
        fputs(note.c_str(), g_log_file);
        fflush(g_log_file);
    }
}

std::wstring log_path() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    return g_log_path;
}

std::wstring previous_log_path() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if(g_previous_log_path.empty() || GetFileAttributesW(g_previous_log_path.c_str()) == INVALID_FILE_ATTRIBUTES)
        return {};
    return g_previous_log_path;
}

void log_to_stdout(bool enable) {
    g_log_stdout = enable;
}

void log(LogLevel level, const char *fmt, ...) {
    char message[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);

    SYSTEMTIME st;
    GetLocalTime(&st);
    const char *level_str = level == LogLevel::Error ? "error" : level == LogLevel::Warning ? "warning" : "info";

    char line[2200];
    snprintf(line, sizeof(line), "%02d:%02d:%02d.%03d %s: %s\n", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, level_str, message);

    std::lock_guard<std::mutex> lock(g_log_mutex);
    if(g_log_file) {
        fputs(line, g_log_file);
        fflush(g_log_file);
    }
    if(g_log_stdout) {
        fputs(line, stdout);
        fflush(stdout);
    }
    OutputDebugStringA(line);
}

std::string av_err(int errnum) {
    char buf[AV_ERROR_MAX_STRING_SIZE] = {};
    if(av_strerror(errnum, buf, sizeof(buf)) < 0)
        snprintf(buf, sizeof(buf), "unknown error %d", errnum);
    return buf;
}

std::string hr_str(HRESULT hr) {
    char buf[32];
    snprintf(buf, sizeof(buf), "0x%08lX", (unsigned long)hr);
    return buf;
}

// ---------------------------------------------------------------------------
// Clock
// ---------------------------------------------------------------------------

double clock_seconds() {
    static const double inv_freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return 1.0 / (double)f.QuadPart;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * inv_freq;
}

void sleep_until(double target_seconds) {
    // One high-resolution timer per thread; they are cheap and never shared.
    thread_local HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);

    for(;;) {
        const double remaining = target_seconds - clock_seconds();
        if(remaining <= 0.0)
            return;

        // Sleep through all but the last half millisecond, then spin.
        if(remaining > 0.0015 && timer) {
            LARGE_INTEGER due;
            due.QuadPart = -(LONGLONG)((remaining - 0.0005) * 10000000.0); // relative, 100 ns units
            SetWaitableTimerEx(timer, &due, 0, nullptr, nullptr, nullptr, 0);
            WaitForSingleObject(timer, INFINITE);
        } else if(remaining > 0.0015) {
            Sleep((DWORD)(remaining * 1000.0) - 1);
        } else {
            YieldProcessor();
        }
    }
}

// ---------------------------------------------------------------------------
// Strings and paths
// ---------------------------------------------------------------------------

std::string to_utf8(const std::wstring &w) {
    if(w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring to_wide(const std::string &s) {
    if(s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

static std::wstring known_folder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring result;
    if(SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, nullptr, &p)))
        result = p;
    CoTaskMemFree(p);
    return result;
}

std::wstring app_data_dir() {
    std::wstring dir = known_folder(FOLDERID_RoamingAppData) + L"\\GSR-Windows";
    create_directories(dir);
    return dir;
}

std::wstring local_app_data_dir() {
    return known_folder(FOLDERID_LocalAppData) + L"\\GSR-Windows";
}

std::wstring videos_dir() {
    return known_folder(FOLDERID_Videos);
}

bool create_directories(const std::wstring &path) {
    if(path.empty())
        return false;
    const int r = SHCreateDirectoryExW(nullptr, path.c_str(), nullptr);
    return r == ERROR_SUCCESS || r == ERROR_ALREADY_EXISTS || r == ERROR_FILE_EXISTS;
}

std::wstring sanitize_filename(const std::wstring &name) {
    std::wstring out;
    for(wchar_t c : name) {
        if(c < 32 || wcschr(L"<>:\"/\\|?*", c))
            continue;
        out.push_back(c);
    }
    // Trailing dots and spaces are not allowed on Windows.
    while(!out.empty() && (out.back() == L'.' || out.back() == L' '))
        out.pop_back();
    while(!out.empty() && out.front() == L' ')
        out.erase(out.begin());
    if(out.size() > 80)
        out.resize(80);
    return out;
}

std::wstring timestamp_for_filename() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t buf[64];
    swprintf(buf, 64, L"%04d-%02d-%02d_%02d-%02d-%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

// The process that produced the most recent input may set the foreground; an
// unassigned key press (0xE8, nothing listens to it) makes that us.
void claim_foreground_right() {
    INPUT in[2] = {};
    in[0].type = in[1].type = INPUT_KEYBOARD;
    in[0].ki.wVk = in[1].ki.wVk = 0xE8;
    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, in, sizeof(INPUT));
    AllowSetForegroundWindow(ASFW_ANY);
}

void bring_to_front(HWND hwnd) {
    if(IsIconic(hwnd))
        ShowWindow(hwnd, SW_RESTORE);
    if(SetForegroundWindow(hwnd) && GetForegroundWindow() == hwnd)
        return;
    claim_foreground_right();
    if(SetForegroundWindow(hwnd) && GetForegroundWindow() == hwnd)
        return;
    // Last resort: share input state with the current foreground thread.
    HWND fg = GetForegroundWindow();
    const DWORD fg_thread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    const DWORD me = GetCurrentThreadId();
    if(fg_thread && fg_thread != me && AttachThreadInput(me, fg_thread, TRUE)) {
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
        AttachThreadInput(me, fg_thread, FALSE);
    }
}

// Reads ProductName (or FileDescription) from an executable's version info.
static std::wstring exe_version_string(const std::wstring &exe_path, const wchar_t *field) {
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(exe_path.c_str(), &handle);
    if(size == 0)
        return {};
    std::vector<BYTE> data(size);
    if(!GetFileVersionInfoW(exe_path.c_str(), 0, size, data.data()))
        return {};

    struct LangCodepage { WORD lang; WORD codepage; } *translations = nullptr;
    UINT translations_len = 0;
    if(!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void**)&translations, &translations_len) || translations_len < sizeof(LangCodepage))
        return {};

    wchar_t query[128];
    swprintf(query, 128, L"\\StringFileInfo\\%04x%04x\\%s", translations[0].lang, translations[0].codepage, field);
    wchar_t *value = nullptr;
    UINT value_len = 0;
    if(!VerQueryValueW(data.data(), query, (void**)&value, &value_len) || !value || value_len == 0)
        return {};
    return value;
}

std::wstring foreground_app_name() {
    HWND hwnd = GetForegroundWindow();
    if(!hwnd)
        return L"Desktop";

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    std::wstring exe_path;
    if(process) {
        wchar_t buf[MAX_PATH * 2];
        DWORD len = MAX_PATH * 2;
        if(QueryFullProcessImageNameW(process, 0, buf, &len))
            exe_path.assign(buf, len);
        CloseHandle(process);
    }

    std::wstring exe_name = exe_path.substr(exe_path.find_last_of(L"\\/") + 1);
    std::wstring lower = exe_name;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
    if(lower.empty() || lower == L"explorer.exe" || lower == L"gsr-win.exe")
        return L"Desktop";

    // Generic names that say nothing about the game; prefer the window title then.
    const wchar_t *generic[] = { L"unreal engine", L"unity", L"game", L"launcher", L"bootstrap" };
    auto is_generic = [&](std::wstring s) {
        std::transform(s.begin(), s.end(), s.begin(), ::towlower);
        for(const wchar_t *g : generic)
            if(s == g) return true;
        return s.empty();
    };

    std::wstring name = sanitize_filename(exe_version_string(exe_path, L"ProductName"));
    if(is_generic(name))
        name = sanitize_filename(exe_version_string(exe_path, L"FileDescription"));
    if(is_generic(name)) {
        wchar_t title[256] = {};
        GetWindowTextW(hwnd, title, 256);
        name = sanitize_filename(title);
    }
    if(is_generic(name)) {
        const size_t dot = exe_name.find_last_of(L'.');
        name = sanitize_filename(exe_name.substr(0, dot));
    }
    return name.empty() ? L"Desktop" : name;
}

} // namespace gsr
