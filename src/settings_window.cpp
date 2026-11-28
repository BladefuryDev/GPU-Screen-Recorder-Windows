#include "settings_window.h"

#include <WebView2.h>
#include <wrl/event.h>
#include <dwmapi.h>
#include <shobjidl.h>
#include <cstdio>

#pragma comment(lib, "dwmapi.lib")

namespace gsr {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

static const wchar_t *kSettingsClass = L"GSRWindowsSettings";
constexpr int kSettingsResourceId = 101; // RCDATA in gsr-win.rc

std::string json_string(const std::string &s) {
    std::string out = "\"";
    for(unsigned char c : s) {
        switch(c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if(c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += (char)c;
                }
        }
    }
    return out + "\"";
}

SettingsWindow::~SettingsWindow() {
    if(hwnd_)
        DestroyWindow(hwnd_);
}

void SettingsWindow::show(HINSTANCE instance, HICON icon, const SettingsCallbacks &callbacks) {
    callbacks_ = callbacks;
    GSR_INFO("settings: open requested (window %s)", hwnd_ ? "already open" : "not open");
    if(hwnd_) {
        bring_to_front(hwnd_);
        return;
    }

    static bool registered = false;
    if(!registered) {
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc = wnd_proc;
        wc.hInstance = instance;
        wc.lpszClassName = kSettingsClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = CreateSolidBrush(RGB(24, 24, 27)); // matches the page, no white flash
        wc.hIcon = icon;
        wc.hIconSm = icon;
        RegisterClassExW(&wc);
        registered = true;
    }

    // 960 x 700 DIPs, centred on the monitor you're using: the one with the
    // active window (Game Bar, the game, ...), else the one with the cursor.
    // Deliberately no remembered position: that monitor might be off or busy.
    HMONITOR mon = nullptr;
    if(HWND fg = GetForegroundWindow())
        mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONULL);
    if(!mon) {
        POINT cursor;
        GetCursorPos(&cursor);
        mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
    }
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    UINT dpi_x = 96, dpi_y = 96;
    using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    if(HMODULE shcore = LoadLibraryW(L"shcore.dll")) {
        if(auto fn = (GetDpiForMonitorFn)GetProcAddress(shcore, "GetDpiForMonitor"))
            fn(mon, 0, &dpi_x, &dpi_y);
    }
    const int w = MulDiv(960, dpi_x, 96), h = MulDiv(700, dpi_x, 96);
    const RECT &wa = mi.rcWork;
    const int x = wa.left + ((wa.right - wa.left) - w) / 2, y = wa.top + ((wa.bottom - wa.top) - h) / 2;

    hwnd_ = CreateWindowExW(0, kSettingsClass, L"GPU Screen Recorder - Settings", WS_OVERLAPPEDWINDOW,
                            x, y, w, h, nullptr, nullptr, instance, this);
    if(!hwnd_) {
        GSR_ERROR("settings: CreateWindowEx failed (%lu)", GetLastError());
        return;
    }
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

    ShowWindow(hwnd_, SW_SHOW);
    bring_to_front(hwnd_);
    create_webview();
}

void SettingsWindow::close() {
    if(hwnd_)
        DestroyWindow(hwnd_);
}

void SettingsWindow::create_webview() {
    const std::wstring data_dir = app_data_dir() + L"\\WebView2";
    HWND hwnd = hwnd_;
    const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, data_dir.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, hwnd](HRESULT result, ICoreWebView2Environment *env) -> HRESULT {
                if(FAILED(result) || !env || hwnd_ != hwnd) {
                    GSR_ERROR("settings: WebView2 environment failed (%s)", hr_str(result).c_str());
                    if(hwnd_ == hwnd)
                        MessageBoxW(hwnd, L"The settings window needs the Microsoft Edge WebView2 Runtime.\n\nYou can still edit the settings file from the tray menu.",
                                    L"GPU Screen Recorder", MB_ICONWARNING);
                    return S_OK;
                }
                return env->CreateCoreWebView2Controller(hwnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                    [this, hwnd](HRESULT result, ICoreWebView2Controller *controller) -> HRESULT {
                        if(FAILED(result) || !controller || hwnd_ != hwnd) {
                            GSR_ERROR("settings: WebView2 controller failed (%s)", hr_str(result).c_str());
                            return S_OK;
                        }
                        controller_ = controller;
                        controller_->get_CoreWebView2(&webview_);

                        ComPtr<ICoreWebView2Controller2> controller2;
                        if(SUCCEEDED(controller_.As(&controller2)))
                            controller2->put_DefaultBackgroundColor({ 255, 24, 24, 27 });

                        ComPtr<ICoreWebView2Settings> settings;
                        webview_->get_Settings(&settings);
                        settings->put_AreDefaultContextMenusEnabled(FALSE);
                        settings->put_IsStatusBarEnabled(FALSE);
                        settings->put_IsZoomControlEnabled(FALSE);
#ifdef NDEBUG
                        settings->put_AreDevToolsEnabled(FALSE);
#endif
                        EventRegistrationToken token;
                        webview_->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                            [this](ICoreWebView2 *, ICoreWebView2WebMessageReceivedEventArgs *args) -> HRESULT {
                                LPWSTR text = nullptr;
                                if(SUCCEEDED(args->TryGetWebMessageAsString(&text)) && text) {
                                    on_message(text);
                                    CoTaskMemFree(text);
                                }
                                return S_OK;
                            }).Get(), &token);

                        // Links in the page open in the real browser, never inside the window.
                        webview_->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                            [](ICoreWebView2 *, ICoreWebView2NewWindowRequestedEventArgs *args) -> HRESULT {
                                args->put_Handled(TRUE);
                                return S_OK;
                            }).Get(), &token);

                        resize();

                        // The page is compiled into the exe.
                        HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(kSettingsResourceId), RT_RCDATA);
                        HGLOBAL data = res ? LoadResource(nullptr, res) : nullptr;
                        if(data) {
                            const std::string html((const char*)LockResource(data), SizeofResource(nullptr, res));
                            webview_->NavigateToString(to_wide(html).c_str());
                        }
                        return S_OK;
                    }).Get());
            }).Get());
    if(FAILED(hr)) {
        GSR_ERROR("settings: CreateCoreWebView2EnvironmentWithOptions failed (%s)", hr_str(hr).c_str());
        MessageBoxW(hwnd_, L"The settings window needs the Microsoft Edge WebView2 Runtime.\n\nYou can still edit the settings file from the tray menu.",
                    L"GPU Screen Recorder", MB_ICONWARNING);
    }
}

void SettingsWindow::resize() {
    if(!controller_ || !hwnd_)
        return;
    RECT rc;
    GetClientRect(hwnd_, &rc);
    controller_->put_Bounds(rc);
}

void SettingsWindow::post_json(const std::string &json) {
    if(webview_)
        webview_->PostWebMessageAsJson(to_wide(json).c_str());
}

void SettingsWindow::refresh() {
    if(webview_ && callbacks_.state_json)
        post_json("{\"type\":\"state\",\"state\":" + callbacks_.state_json() + "}");
}

void SettingsWindow::notice(const std::string &message) {
    post_json("{\"type\":\"saved\",\"message\":" + json_string(message) + "}");
}

void SettingsWindow::show_section(const std::string &page, const std::string &anchor) {
    const std::string json = "{\"type\":\"goto\",\"page\":" + json_string(page) + ",\"anchor\":" + json_string(anchor) + "}";
    if(page_ready_ && webview_)
        post_json(json);
    else
        pending_section_ = json;
}

void SettingsWindow::on_message(const std::wstring &wmessage) {
    const std::string message = to_utf8(wmessage);
    const size_t nl = message.find('\n');
    const std::string command = message.substr(0, nl);
    const std::string payload = nl == std::string::npos ? "" : message.substr(nl + 1);

    if(command == "ready") {
        page_ready_ = true;
        refresh();
        if(!pending_section_.empty()) {
            post_json(pending_section_);
            pending_section_.clear();
        }
    } else if(command == "save") {
        const std::string result = callbacks_.save ? callbacks_.save(payload) : "Not saved.";
        post_json("{\"type\":\"saved\",\"message\":" + json_string(result) + "}");
        refresh();
    } else if(command == "browse" || command.rfind("browse:", 0) == 0) {
        // browse:<setting key>, e.g. browse:replay.folder (plain "browse" = videos folder)
        browse_folder(command.size() > 7 ? command.substr(7) : "general.output_folder");
    } else if(command == "hotkeys:off" || command == "hotkeys:on") {
        const bool off = command == "hotkeys:off";
        if(off != hotkeys_suspended_ && callbacks_.suspend_hotkeys) {
            hotkeys_suspended_ = off;
            callbacks_.suspend_hotkeys(off);
        }
    } else if(command == "autostart:1" || command == "autostart:0") {
        if(callbacks_.set_autostart)
            callbacks_.set_autostart(command.back() == '1');
    } else if(command == "update:check") {
        if(callbacks_.check_updates)
            callbacks_.check_updates();
    } else if(command == "update:install") {
        if(callbacks_.install_update)
            callbacks_.install_update();
    } else if(command == "gamebar:add" || command == "gamebar:remove") {
        if(callbacks_.gamebar_widget)
            callbacks_.gamebar_widget(command == "gamebar:add");
    } else if(command.rfind("open:", 0) == 0) {
        if(callbacks_.open)
            callbacks_.open(command.substr(5));
    }
}

void SettingsWindow::browse_folder(const std::string &key) {
    ComPtr<IFileOpenDialog> dialog;
    if(FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        return;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(key == "replay.folder" ? L"Where should the replay buffer be kept? (an SSD is best)" : L"Where should videos be saved?");
    if(FAILED(dialog->Show(hwnd_)))
        return; // cancelled
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if(SUCCEEDED(dialog->GetResult(&item)) && SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
        post_json("{\"type\":\"folder\",\"key\":" + json_string(key) + ",\"path\":" + json_string(to_utf8(path)) + "}");
        CoTaskMemFree(path);
    }
}

LRESULT CALLBACK SettingsWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    SettingsWindow *self = (SettingsWindow*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch(msg) {
        case WM_NCCREATE: {
            auto *cs = (CREATESTRUCTW*)lp;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            break;
        }
        case WM_SIZE:
            if(self) self->resize();
            return 0;
        case WM_GETMINMAXINFO: {
            auto *mmi = (MINMAXINFO*)lp;
            const UINT dpi = GetDpiForWindow(hwnd);
            mmi->ptMinTrackSize = { MulDiv(760, dpi, 96), MulDiv(520, dpi, 96) };
            return 0;
        }
        case WM_DPICHANGED: {
            const RECT *r = (const RECT*)lp;
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if(self) {
                if(self->hotkeys_suspended_ && self->callbacks_.suspend_hotkeys)
                    self->callbacks_.suspend_hotkeys(false);
                self->hotkeys_suspended_ = false;
                if(self->controller_)
                    self->controller_->Close();
                self->controller_.Reset();
                self->webview_.Reset();
                self->hwnd_ = nullptr;
                self->page_ready_ = false;
                self->pending_section_.clear();
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace gsr
