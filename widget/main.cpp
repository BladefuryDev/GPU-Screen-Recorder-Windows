// Xbox Game Bar widget for GPU Screen Recorder for Windows.
//
// A UWP app whose only view lives inside the Win+G overlay. It shows what the
// tray app is doing and sends it commands. The UI is built in code (no XAML
// markup compiler), so it builds with plain cl.exe + the Windows SDK.
//
// Talking to gsr-win.exe: the widget runs sandboxed (AppContainer) and may only
// touch its own data folder, but gsr-win can read and write that folder. So:
//   LocalState\status.ini   written by gsr-win (heartbeat + state)
//   LocalState\command.txt  written here, picked up and deleted by gsr-win

#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <unknwn.h>
#undef GetCurrentTime // windows.h macro clashes with a XAML method name
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.ApplicationModel.Activation.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Core.h>
#include <winrt/Windows.UI.Text.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <winrt/Windows.UI.Xaml.Shapes.h>
#include <winrt/Microsoft.Gaming.XboxGameBar.h>

#include <cstdio>
#include <cstdarg>
#include <string>
#include <map>
#include <chrono>

using namespace winrt;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::ApplicationModel::Activation;
using namespace winrt::Windows::UI;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml::Media;
using namespace winrt::Microsoft::Gaming::XboxGameBar;
namespace Shapes = winrt::Windows::UI::Xaml::Shapes;

namespace {

int64_t unix_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::wstring local_folder() {
    return std::wstring(Windows::Storage::ApplicationData::Current().LocalFolder().Path());
}

} // namespace

// Problems go to LocalState\widget.log (the widget has no console).
void widget_log(const wchar_t *fmt, ...) {
    wchar_t msg[1024];
    va_list args;
    va_start(args, fmt);
    vswprintf(msg, 1024, fmt, args);
    va_end(args);
    OutputDebugStringW(msg);
    try {
        FILE *f = _wfopen((local_folder() + L"\\widget.log").c_str(), L"ab");
        if(f) {
            fprintf(f, "%lld %ls\n", (long long)unix_ms(), msg);
            fclose(f);
        }
    } catch(...) {}
}

namespace {

// status.ini: key=value lines, UTF-8.
std::map<std::string, std::string> read_status() {
    std::map<std::string, std::string> values;
    FILE *f = _wfopen((local_folder() + L"\\status.ini").c_str(), L"rb");
    if(!f)
        return values;
    char line[2048];
    while(fgets(line, sizeof(line), f)) {
        std::string s(line);
        while(!s.empty() && (s.back() == '\n' || s.back() == '\r'))
            s.pop_back();
        const size_t eq = s.find('=');
        if(eq != std::string::npos)
            values[s.substr(0, eq)] = s.substr(eq + 1);
    }
    fclose(f);
    return values;
}

void send_command(const char *command) {
    // Unique id per command, so the same command twice in a row is not lost.
    FILE *f = _wfopen((local_folder() + L"\\command.txt").c_str(), L"wb");
    if(!f)
        return;
    fprintf(f, "%s %lld\nend\n", command, (long long)unix_ms());
    fclose(f);
}

hstring utf8(const std::string &s) {
    return hstring(winrt::to_hstring(s));
}

std::wstring clock_text(int64_t seconds) {
    wchar_t buf[32];
    if(seconds >= 3600)
        swprintf(buf, 32, L"%lld:%02lld:%02lld", seconds / 3600, (seconds / 60) % 60, seconds % 60);
    else
        swprintf(buf, 32, L"%lld:%02lld", seconds / 60, seconds % 60);
    return buf;
}

SolidColorBrush brush(uint8_t a, uint8_t r, uint8_t g, uint8_t b) {
    return SolidColorBrush(ColorHelper::FromArgb(a, r, g, b));
}

// For commands that open a window (settings, Explorer). Windows only lets the
// process that got the last click bring a window to the front; that's us, so we
// pass the right on (to any process: gsr-win and Explorer) before asking.
// gsrwin: links can't be used for this: Windows' launcher won't resolve a
// desktop app's link for a sandboxed app ("Get an app to open this link").
void send_command_to_front(const char *command) {
    // Not in the app (WindowsApp) import library, but user32 is loaded and has it.
    using AllowFn = BOOL(WINAPI *)(DWORD);
    static const AllowFn allow = [] {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        return user32 ? (AllowFn)GetProcAddress(user32, "AllowSetForegroundWindow") : nullptr;
    }();
    if(allow)
        allow(ASFW_ANY);
    send_command(command);
}

// Set once Game Bar has created the widget.
XboxGameBarWidget g_widget{ nullptr };

// Opens a gsrwin: link (handled by gsr-win.exe). Inside Game Bar it goes through
// the widget's own launcher, so Game Bar gets the launched window in front of
// its overlay; outside Game Bar (testing) the plain Windows launcher.
void launch(const wchar_t *uri) {
    try {
        if(g_widget)
            g_widget.LaunchUriAsync(Uri(uri));
        else
            Windows::System::Launcher::LaunchUriAsync(Uri(uri));
    } catch(winrt::hresult_error const &e) {
        widget_log(L"launch %s: 0x%08X %s", uri, (unsigned)e.code().value, e.message().c_str());
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Widget view
// ---------------------------------------------------------------------------

struct WidgetView {
    Grid root{ nullptr };
    Shapes::Ellipse dot{ nullptr };
    TextBlock title{ nullptr };
    TextBlock detail{ nullptr };
    Button save_button{ nullptr };
    Button minute_button{ nullptr };
    Button record_button{ nullptr };
    TextBlock record_label{ nullptr };
    ToggleSwitch replay_switch{ nullptr };
    Button start_button{ nullptr };
    Button settings_button{ nullptr };
    HyperlinkButton show_button{ nullptr };
    StackPanel controls{ nullptr };
    DispatcherTimer timer{ nullptr };
    bool syncing = false;

    static Button make_button(const wchar_t *glyph, const wchar_t *text, TextBlock *label_out = nullptr) {
        StackPanel content;
        content.Orientation(Orientation::Horizontal);
        content.Spacing(8);
        TextBlock icon;
        icon.FontFamily(FontFamily(L"Segoe MDL2 Assets"));
        icon.Text(glyph);
        icon.VerticalAlignment(VerticalAlignment::Center);
        TextBlock label;
        label.Text(text);
        label.VerticalAlignment(VerticalAlignment::Center);
        content.Children().Append(icon);
        content.Children().Append(label);
        if(label_out)
            *label_out = label;

        Button b;
        b.Content(content);
        b.HorizontalAlignment(HorizontalAlignment::Stretch);
        b.HorizontalContentAlignment(HorizontalAlignment::Center);
        b.Padding(ThicknessHelper::FromLengths(10, 8, 10, 8));
        return b;
    }

    UIElement build() {
        root = Grid();
        root.RequestedTheme(ElementTheme::Dark);
        root.Padding(ThicknessHelper::FromUniformLength(14));

        StackPanel panel;
        panel.Spacing(10);

        // Status line: coloured dot + state, small detail line under it.
        StackPanel header;
        header.Orientation(Orientation::Horizontal);
        header.Spacing(8);
        dot = Shapes::Ellipse();
        dot.Width(10);
        dot.Height(10);
        dot.VerticalAlignment(VerticalAlignment::Center);
        title = TextBlock();
        title.FontSize(15);
        title.FontWeight(Windows::UI::Text::FontWeights::SemiBold());
        header.Children().Append(dot);
        header.Children().Append(title);

        // Header row: status on the left, Settings gear on the right.
        Grid header_row;
        ColumnDefinition hc1, hc2;
        hc1.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
        hc2.Width(GridLengthHelper::Auto());
        header_row.ColumnDefinitions().Append(hc1);
        header_row.ColumnDefinitions().Append(hc2);
        settings_button = Button();
        TextBlock gear;
        gear.FontFamily(FontFamily(L"Segoe MDL2 Assets"));
        gear.Text(L"");
        gear.FontSize(15);
        settings_button.Content(gear);
        settings_button.Background(brush(0, 0, 0, 0));
        settings_button.BorderThickness(ThicknessHelper::FromUniformLength(0));
        settings_button.Padding(ThicknessHelper::FromLengths(8, 4, 8, 4));
        settings_button.VerticalAlignment(VerticalAlignment::Center);
        ToolTipService::SetToolTip(settings_button, box_value(L"Settings"));
        settings_button.Click([](auto &&, auto &&) { send_command_to_front("open-settings"); });
        Grid::SetColumn(settings_button, 1);
        header_row.Children().Append(header);
        header_row.Children().Append(settings_button);

        // Detail line, with "Show" after a save (opens Explorer on the new clip).
        Grid detail_row;
        ColumnDefinition dc1, dc2;
        dc1.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
        dc2.Width(GridLengthHelper::Auto());
        detail_row.ColumnDefinitions().Append(dc1);
        detail_row.ColumnDefinitions().Append(dc2);
        detail = TextBlock();
        detail.FontSize(12);
        detail.Opacity(0.7);
        detail.VerticalAlignment(VerticalAlignment::Center);
        detail.TextTrimming(TextTrimming::CharacterEllipsis);
        show_button = HyperlinkButton();
        show_button.Content(box_value(L"Show in folder"));
        show_button.FontSize(12);
        show_button.Padding(ThicknessHelper::FromLengths(8, 0, 0, 0));
        show_button.Foreground(brush(255, 134, 209, 0));
        show_button.Visibility(Visibility::Collapsed);
        show_button.Click([](auto &&, auto &&) { send_command_to_front("show-last"); });
        Grid::SetColumn(show_button, 1);
        detail_row.Children().Append(detail);
        detail_row.Children().Append(show_button);

        panel.Children().Append(header_row);
        panel.Children().Append(detail_row);

        controls = StackPanel();
        controls.Spacing(8);

        save_button = make_button(L"", L"Save replay");
        save_button.Background(brush(255, 118, 185, 0));  // the tray icon's green
        save_button.Foreground(brush(255, 10, 10, 10));
        save_button.Click([](auto &&, auto &&) { send_command("save-replay"); });

        Grid row;
        ColumnDefinition c1, c2;
        row.ColumnDefinitions().Append(c1);
        row.ColumnDefinitions().Append(c2);
        row.ColumnSpacing(8);
        minute_button = make_button(L"", L"Last minute");
        minute_button.Click([](auto &&, auto &&) { send_command("save-replay-1min"); });
        record_button = make_button(L"", L"Record", &record_label);
        record_button.Click([](auto &&, auto &&) { send_command("toggle-record"); });
        Grid::SetColumn(record_button, 1);
        row.Children().Append(minute_button);
        row.Children().Append(record_button);

        replay_switch = ToggleSwitch();
        replay_switch.Header(box_value(L"Instant Replay"));
        replay_switch.Toggled([this](auto &&, auto &&) {
            if(!syncing)
                send_command("toggle-replay");
        });

        controls.Children().Append(save_button);
        controls.Children().Append(row);
        controls.Children().Append(replay_switch);
        panel.Children().Append(controls);

        // Shown when the tray app isn't running.
        start_button = make_button(L"", L"Start GPU Screen Recorder");
        start_button.Click([](auto &&, auto &&) { launch(L"gsrwin:start"); });
        panel.Children().Append(start_button);

        root.Children().Append(panel);

        timer = DispatcherTimer();
        timer.Interval(std::chrono::milliseconds(500));
        timer.Tick([this](auto &&, auto &&) {
            try {
                refresh();
            } catch(winrt::hresult_error const &e) {
                widget_log(L"refresh: 0x%08X %s", (unsigned)e.code().value, e.message().c_str());
            }
        });
        timer.Start();
        refresh();
        return root;
    }

    void refresh() {
        const auto s = read_status();
        auto get = [&](const char *k) { auto it = s.find(k); return it == s.end() ? std::string() : it->second; };
        const int64_t heartbeat = _atoi64(get("heartbeat").c_str());
        const bool alive = heartbeat > 0 && unix_ms() - heartbeat < 5000;

        controls.Visibility(alive ? Visibility::Visible : Visibility::Collapsed);
        start_button.Visibility(alive ? Visibility::Collapsed : Visibility::Visible);
        settings_button.Visibility(alive ? Visibility::Visible : Visibility::Collapsed);
        show_button.Visibility(Visibility::Collapsed);
        if(!alive) {
            dot.Fill(brush(255, 120, 120, 120));
            title.Text(L"Not running");
            detail.Text(L"Start the tray app to use Instant Replay.");
            return;
        }

        const bool replay = get("replay") == "1";
        const bool recording = get("recording") == "1";
        const int replay_seconds = atoi(get("replay_seconds").c_str());

        if(recording) {
            const int64_t since = _atoi64(get("recording_since").c_str());
            dot.Fill(brush(255, 230, 40, 40));
            title.Text(L"Recording  " + clock_text(since > 0 ? (unix_ms() - since) / 1000 : 0));
        } else if(replay) {
            dot.Fill(brush(255, 118, 185, 0));
            title.Text(L"Instant Replay on");
        } else {
            dot.Fill(brush(255, 140, 140, 140));
            title.Text(L"Idle");
        }

        // Detail: the last save for a few seconds, otherwise the buffer length.
        const int64_t saved_at = _atoi64(get("last_saved_time").c_str());
        const std::string last = get("last_saved");
        const std::string error = get("last_error");
        if(saved_at > 0 && unix_ms() - saved_at < 15000) {
            if(!error.empty()) {
                detail.Text(utf8(error));
            } else {
                detail.Text(L"Saved " + std::wstring(utf8(last.substr(last.find_last_of("\\/") + 1))));
                show_button.Visibility(Visibility::Visible);
            }
        } else if(replay) {
            detail.Text(L"Keeping the last " + clock_text(replay_seconds) + L"  ·  Win+Alt+G saves it");
        } else {
            detail.Text(L"Turn on Instant Replay to save what just happened.");
        }

        record_label.Text(recording ? L"Stop" : L"Record");
        save_button.IsEnabled(replay && get("saving") != "1");
        minute_button.IsEnabled(replay && replay_seconds >= 60 && get("saving") != "1");

        syncing = true;
        replay_switch.IsOn(replay);
        syncing = false;
    }
};

// ---------------------------------------------------------------------------
// App
// ---------------------------------------------------------------------------

struct App : ApplicationT<App> {
    XboxGameBarWidget widget{ nullptr };
    WidgetView view;
    bool ui_built = false;

    App() {
        UnhandledException([](auto &&, UnhandledExceptionEventArgs const &e) {
            widget_log(L"unhandled: 0x%08X %s", (unsigned)e.Exception().value, e.Message().c_str());
        });
    }

    void show() {
        if(!ui_built) {
            Frame frame;
            frame.Content(view.build());
            frame.Background(brush(0xD8, 0x1C, 0x1C, 0x1E));
            Window::Current().Content(frame);
            ui_built = true;
        }
        Window::Current().Activate();
    }

    // Opened from the Start menu / shell: same view in a normal window (handy for testing).
    void OnLaunched(LaunchActivatedEventArgs const &) {
        try {
            show();
        } catch(winrt::hresult_error const &ex) {
            widget_log(L"OnLaunched: 0x%08X %s", (unsigned)ex.code().value, ex.message().c_str());
        }
    }

    void OnActivated(IActivatedEventArgs const &e) {
        try {
            activate(e);
        } catch(winrt::hresult_error const &ex) {
            widget_log(L"OnActivated: 0x%08X %s", (unsigned)ex.code().value, ex.message().c_str());
        }
    }

    void activate(IActivatedEventArgs const &e) {
        XboxGameBarWidgetActivatedEventArgs widget_args{ nullptr };
        if(e.Kind() == ActivationKind::Protocol) {
            auto protocol_args = e.try_as<IProtocolActivatedEventArgs>();
            if(protocol_args && protocol_args.Uri().SchemeName() == L"ms-gamebarwidget")
                widget_args = e.try_as<XboxGameBarWidgetActivatedEventArgs>();
        }

        if(!widget_args) {
            show();
            return;
        }
        // Game Bar: a launch activation means a (new) Game Bar session wants the
        // widget. Normally that's a fresh process, but if Game Bar restarted while
        // this one lived on, the old widget object belongs to the dead session:
        // build everything again for the new one (skipping it left a gray widget).
        if(widget_args.IsLaunchActivation()) {
            if(widget)
                widget_log(L"launch activation while already set up (Game Bar restarted?): rebuilding");
            build_widget(widget_args);
        }
    }

    // A fresh view, frame and XboxGameBarWidget for this Game Bar session.
    void build_widget(XboxGameBarWidgetActivatedEventArgs const &args) {
        if(view.timer)
            view.timer.Stop();
        view = WidgetView{};
        Frame frame;
        frame.Content(view.build());
        frame.Background(brush(0xB0, 0x1C, 0x1C, 0x1E)); // see-through, like Game Bar's own widgets
        Window::Current().Content(frame);
        ui_built = true;
        widget = XboxGameBarWidget(args, Window::Current().CoreWindow(), frame);
        g_widget = widget;
        watch_close();
        Window::Current().Activate();
    }

    // When Game Bar closes the widget (or exits), end this process, so the next
    // Game Bar session always starts the widget fresh instead of reusing a
    // process tied to the old one.
    void watch_close() {
        if(close_watched)
            return;
        close_watched = true;
        Window::Current().Closed([this](auto &&, auto &&) {
            widget_log(L"window closed: ending the widget process");
            if(view.timer)
                view.timer.Stop();
            widget = nullptr;
            g_widget = nullptr;
            Application::Current().Exit();
        });
    }
    bool close_watched = false;
};

int __stdcall wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // XAML needs the main thread in the multi-threaded apartment before it starts
    // ("The Application Object must initially be accessed from the multi-thread
    // apartment"); it then creates its own UI thread.
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        Application::Start([](auto &&) { winrt::make<App>(); });
    } catch(winrt::hresult_error const &e) {
        widget_log(L"Application::Start failed: 0x%08X %s", (unsigned)e.code().value, e.message().c_str());
    } catch(std::exception const &e) {
        widget_log(L"Application::Start failed: %S", e.what());
    }
    return 0;
}
