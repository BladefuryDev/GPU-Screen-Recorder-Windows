// Shared helpers: logging, the monotonic clock, strings and paths.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>
#include <cstdint>
#include <cstdarg>

namespace gsr {

// ---------------------------------------------------------------------------
// Logging
// ---------------------------------------------------------------------------

enum class LogLevel { Info, Warning, Error };

// Opens the log file (truncated each launch). Safe to call once at startup.
// |keep_previous| first moves the last run's log to <name>-previous.<ext>.
void log_open(const std::wstring &path, bool keep_previous = false);
// The file the log actually went to (empty if none could be opened).
std::wstring log_path();
// The last run's log kept by log_open (empty if there is none).
std::wstring previous_log_path();
// Also print log lines to stdout (used by the command-line test modes).
void log_to_stdout(bool enable);
// printf-style log line, thread safe.
void log(LogLevel level, const char *fmt, ...);

#define GSR_INFO(...)  ::gsr::log(::gsr::LogLevel::Info, __VA_ARGS__)
#define GSR_WARN(...)  ::gsr::log(::gsr::LogLevel::Warning, __VA_ARGS__)
#define GSR_ERROR(...) ::gsr::log(::gsr::LogLevel::Error, __VA_ARGS__)

// FFmpeg error code -> readable text.
std::string av_err(int errnum);
// HRESULT -> "0x887A0026" style text.
std::string hr_str(HRESULT hr);

// ---------------------------------------------------------------------------
// Clock (upstream: clock_get_monotonic_seconds)
// ---------------------------------------------------------------------------

// Seconds since an arbitrary start point, from QueryPerformanceCounter.
double clock_seconds();

// Sleeps until clock_seconds() >= target, with sub-millisecond precision
// (high-resolution waitable timer, then a short spin for the last bit).
void sleep_until(double target_seconds);

// ---------------------------------------------------------------------------
// Strings and paths
// ---------------------------------------------------------------------------

std::string  to_utf8(const std::wstring &w);
std::wstring to_wide(const std::string &s);

// %APPDATA%\GSR-Windows (created if missing).
std::wstring app_data_dir();
// %LOCALAPPDATA%\GSR-Windows (machine-local; not created here).
std::wstring local_app_data_dir();
// The user's Videos known folder.
std::wstring videos_dir();
// Creates every missing directory along the path.
bool create_directories(const std::wstring &path);
// Strips characters Windows does not allow in file names.
std::wstring sanitize_filename(const std::wstring &name);

// "2026-11-27_19-39-12" in local time (upstream: gsr_get_date_str).
std::wstring timestamp_for_filename();

// Brings |hwnd| to the front even when we aren't the foreground process (a tray
// app reacting to a Game Bar widget click). Windows' focus-stealing rules block
// a plain SetForegroundWindow then; these are the standard ways around it.
void bring_to_front(HWND hwnd);
// Gets the right to set the foreground window, so a window another process is
// about to open (Explorer) may come to the front too.
void claim_foreground_right();

// Name of the game (or app) that owns the foreground window, for the
// ShadowPlay-style per-game folders. Returns L"Desktop" for the shell.
std::wstring foreground_app_name();

} // namespace gsr
