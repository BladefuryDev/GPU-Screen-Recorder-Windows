// Settings window: a native window hosting a WebView2 page (src/settings.html,
// compiled into the exe as a resource).
//
// Page -> app messages are plain text, first line = command:
//   ready                 page loaded, send it the state
//   save\n<key=value...>  new settings ("section.key=value" per line)
//   browse[:key]          pick a folder for a setting (default: the videos folder)
//   hotkeys:off / on      pause our hotkeys while a key field is listening
//   autostart:1 / 0       Start with Windows
//   open:config / open:log / open:folder
//   gamebar:add / gamebar:remove   the Xbox Game Bar widget
//   update:check          look for a newer release now
//   update:install        install the update that was found
// App -> page messages are JSON objects with a "type" field.
#pragma once

#include "util.h"

#include <functional>
#include <string>
#include <wrl/client.h>
#include <WebView2.h>

namespace gsr {

struct SettingsCallbacks {
    std::function<std::string()> state_json;                      // everything the page shows
    std::function<std::string(const std::string &ini)> save;      // returns the message to show
    std::function<void(bool suspended)> suspend_hotkeys;
    std::function<void(bool on)> set_autostart;
    std::function<void(const std::string &what)> open;            // "config", "log", "folder"
    std::function<void(bool add)> gamebar_widget;                 // add / remove the Game Bar widget
    std::function<void()> check_updates;                          // "Check now"
    std::function<void()> install_update;                         // "Update now" under the changelog
};

class SettingsWindow {
public:
    ~SettingsWindow();

    // Opens the window, or brings it to the front if it's already open.
    void show(HINSTANCE instance, HICON icon, const SettingsCallbacks &callbacks);
    bool is_open() const { return hwnd_ != nullptr; }
    // Closes the window (call while the message loop still runs: WebView2 needs it).
    void close();
    // Sends the page a fresh copy of the state (after something changed).
    void refresh();
    // Shows |message| in the page's status line.
    void notice(const std::string &message);
    // Switches to |page| and scrolls to the card |anchor| (once the page has loaded).
    void show_section(const std::string &page, const std::string &anchor);

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    void create_webview();
    void on_message(const std::wstring &message);
    void post_json(const std::string &json);
    void browse_folder(const std::string &key);
    void resize();

    HWND hwnd_ = nullptr;
    SettingsCallbacks callbacks_;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2> webview_;
    bool hotkeys_suspended_ = false;
    bool page_ready_ = false;          // the page said "ready"
    std::string pending_section_;      // show_section() before that
};

// "text" with JSON escaping and quotes.
std::string json_string(const std::string &s);

} // namespace gsr
