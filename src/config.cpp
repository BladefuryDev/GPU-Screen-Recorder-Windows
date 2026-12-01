#include "config.h"
#include "util.h"

#include <fstream>
#include <sstream>
#include <map>
#include <algorithm>

namespace gsr {

static const char *kDefaultConfig = R"(; GPU Screen Recorder for Windows - settings
; Edit, save, then pick "Reload settings" from the tray menu (or restart).
; Lines starting with ; are comments.

[general]
; Where videos go. Empty = your Videos folder\GPU Screen Recorder
output_folder =
; Put each video in a folder named after the game, like ShadowPlay did
game_folders = true
; mp4 or mkv
container = mp4
; Windows notification when a replay or recording is saved
notifications = true
; Short sound on save / start / stop (heard even over fullscreen games)
sounds = true
; Turn Instant Replay on when the program starts
replay_on_launch = true
; Look for a newer version on GitHub when the program starts (asks before
; installing, at most once per launch)
check_updates = true

[capture]
; focused = the monitor your game (foreground window) is on
; primary, or a number (1, 2, ...), or a device name like \\.\DISPLAY2
monitor = focused
; With monitor = focused: switch monitors mid-recording when you move to another screen
follow_focus = true
fps = 60
; native, or WIDTHxHEIGHT to scale (e.g. 1920x1080)
resolution = native
cursor = true

[video]
; h264, hevc or av1 (av1 needs an RTX 40 / Radeon RX 7000 series or newer)
codec = h264
; cbr = fixed bitrate (steady RAM use for the replay buffer, ShadowPlay style)
; vbr = constant quality with a variable bitrate
; qp  = constant quantizer (upstream's default for plain recordings)
bitrate_mode = cbr
; Used by cbr. ShadowPlay "High" at 1080p60 was 50000
bitrate_kbps = 40000
; Used by vbr and qp: medium, high, very_high, ultra
quality = very_high
; Seconds between keyframes. Replays start on a keyframe.
keyint = 2
; performance or quality (quality = slower preset, multipass, B-frames)
tune = performance

[audio]
; Each trackN line is one audio track in the video. Mix several sources into
; one track with |  e.g.  track1 = default_output|default_input
; default_output = what you hear (desktop/game), default_input = your mic,
; or part of a device name as Windows shows it, e.g. "Headset Microphone".
; app:NAME.exe = only that program (e.g. app:Discord.exe), and
; desktop_except:NAME.exe = everything you hear except that one program
; (Windows can leave out only one program per track).
; Easier: tray menu > Audio tracks, tick what should get its own track.
; Leave every track empty for no audio.
track1 = default_output
; With two or more tracks, also put a mix of everything first. Most players
; and sites only play the first track; editors see all of them.
mix_track = true
bitrate_kbps = 160
; Shift audio relative to video in milliseconds (positive = later)
offset_ms = 0

[replay]
; How many seconds Instant Replay keeps
seconds = 300
; ram  = keep the replay buffer in memory (fastest; 5 min at 40 Mbps is ~1.5 GB)
; disk = keep it in files instead, for PCs without RAM to spare. Only a small
;        index stays in memory. The files are deleted automatically.
storage = ram
; Folder for storage = disk (an SSD is best). Empty = %LOCALAPPDATA%\GSR-Windows\ReplayBuffer
folder =

[hotkeys]
; Modifiers: Ctrl, Alt, Shift, Win. Keys: F1-F24, A-Z, 0-9, PrintScreen,
; Insert, Delete, Home, End, PageUp, PageDown, Pause, ScrollLock, Numpad0-9.
; Leave empty to disable a hotkey.
save_replay = Alt+F10
save_replay_1min = Alt+F11
save_replay_10min = Alt+F12
toggle_replay = Alt+Shift+F10
toggle_record = Alt+F9
; Also answer Windows Game Bar's shortcuts instead of Game Bar:
; Win+Alt+G = save replay, Win+Alt+R = start/stop recording. (Win+G still
; opens the Game Bar overlay.)
gamebar_shortcuts = true

[overlay]
; A small icon in a corner of the recorded screen, ShadowPlay style: the ring
; while Instant Replay runs, the ring with the green dot while recording,
; nothing when neither runs. It never shows up in your videos.
enabled = true
; top_left, top_right, bottom_left or bottom_right
corner = top_right
; Distance from that corner's edges, in pixels at 100% display scaling
offset_x = 16
offset_y = 16
)";

std::wstring config_path() {
    return app_data_dir() + L"\\config.ini";
}

const char *codec_name(VideoCodec c) {
    switch(c) {
        case VideoCodec::H264: return "h264";
        case VideoCodec::HEVC: return "hevc";
        case VideoCodec::AV1:  return "av1";
    }
    return "h264";
}

static std::string trim(std::string s) {
    const char *ws = " \t\r\n";
    s.erase(0, s.find_first_not_of(ws));
    const size_t end = s.find_last_not_of(ws);
    s.erase(end == std::string::npos ? 0 : end + 1);
    return s;
}

static std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
    return s;
}

static bool parse_bool(const std::string &v, bool fallback) {
    const std::string l = lower(v);
    if(l == "true" || l == "yes" || l == "1" || l == "on") return true;
    if(l == "false" || l == "no" || l == "0" || l == "off") return false;
    return fallback;
}

static unsigned key_name_to_vk(const std::string &name) {
    const std::string n = lower(name);
    if(n.size() == 1 && n[0] >= 'a' && n[0] <= 'z') return 'A' + (n[0] - 'a');
    if(n.size() == 1 && n[0] >= '0' && n[0] <= '9') return n[0];
    if(n.size() >= 2 && n[0] == 'f') {
        const int f = atoi(n.c_str() + 1);
        if(f >= 1 && f <= 24) return VK_F1 + (f - 1);
    }
    if(n.rfind("numpad", 0) == 0 && n.size() == 7 && isdigit((unsigned char)n[6])) return VK_NUMPAD0 + (n[6] - '0');
    static const std::map<std::string, unsigned> named = {
        {"printscreen", VK_SNAPSHOT}, {"print", VK_SNAPSHOT}, {"insert", VK_INSERT}, {"delete", VK_DELETE},
        {"home", VK_HOME}, {"end", VK_END}, {"pageup", VK_PRIOR}, {"pagedown", VK_NEXT},
        {"pause", VK_PAUSE}, {"scrolllock", VK_SCROLL}, {"space", VK_SPACE}, {"tab", VK_TAB},
        {"up", VK_UP}, {"down", VK_DOWN}, {"left", VK_LEFT}, {"right", VK_RIGHT},
    };
    auto it = named.find(n);
    return it == named.end() ? 0 : it->second;
}

static Hotkey parse_hotkey(const std::string &text) {
    Hotkey hk;
    hk.text = text;
    if(text.empty())
        return hk;

    std::stringstream ss(text);
    std::string part;
    while(std::getline(ss, part, '+')) {
        const std::string p = lower(trim(part));
        if(p == "ctrl" || p == "control") hk.modifiers |= MOD_CONTROL;
        else if(p == "alt") hk.modifiers |= MOD_ALT;
        else if(p == "shift") hk.modifiers |= MOD_SHIFT;
        else if(p == "win" || p == "super") hk.modifiers |= MOD_WIN;
        else {
            hk.vk = key_name_to_vk(p);
            if(hk.vk == 0)
                GSR_WARN("config: unknown key '%s' in hotkey '%s'", p.c_str(), text.c_str());
        }
    }
    return hk;
}

std::map<std::string, std::string> read_config_values(const std::wstring &path) {
    // section.key -> value
    std::map<std::string, std::string> values;
    {
        std::ifstream in(path, std::ios::binary);
        std::string line, section;
        bool first = true;
        while(std::getline(in, line)) {
            if(first && line.size() >= 3 && (unsigned char)line[0] == 0xEF) // UTF-8 BOM
                line.erase(0, 3);
            first = false;
            line = trim(line);
            if(line.empty() || line[0] == ';' || line[0] == '#')
                continue;
            if(line.front() == '[' && line.back() == ']') {
                section = lower(trim(line.substr(1, line.size() - 2)));
                continue;
            }
            const size_t eq = line.find('=');
            if(eq == std::string::npos)
                continue;
            values[section + "." + lower(trim(line.substr(0, eq)))] = trim(line.substr(eq + 1));
        }
    }
    return values;
}

bool save_config_values(const std::wstring &path, const std::map<std::string, std::string> &values) {
    std::stringstream tmpl(kDefaultConfig);
    std::string out, line, section;
    while(std::getline(tmpl, line)) {
        const std::string t = trim(line);
        if(!t.empty() && t.front() == '[' && t.back() == ']') {
            section = lower(t.substr(1, t.size() - 2));
            out += line + "\r\n";
            continue;
        }
        const size_t eq = t.find('=');
        if(t.empty() || t[0] == ';' || eq == std::string::npos) {
            out += line + "\r\n";
            continue;
        }
        const std::string key = lower(trim(t.substr(0, eq)));
        if(section == "audio" && key == "track1") {
            // Every trackN the caller has, in order (none = no audio).
            int written = 0;
            for(int i = 1; i <= 16; ++i) {
                auto it = values.find("audio.track" + std::to_string(i));
                if(it == values.end() || it->second.empty())
                    continue;
                out += "track" + std::to_string(++written) + " = " + it->second + "\r\n";
            }
            if(written == 0)
                out += "track1 =\r\n";
            continue;
        }
        auto it = values.find(section + "." + key);
        out += key + " = " + (it != values.end() ? it->second : trim(t.substr(eq + 1))) + "\r\n";
    }

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << out;
    return file.good();
}

Config load_config(const std::wstring &path) {
    if(GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::ofstream out(path, std::ios::binary);
        out << kDefaultConfig;
        GSR_INFO("config: wrote default settings to %s", to_utf8(path).c_str());
    }
    const std::map<std::string, std::string> values = read_config_values(path);

    auto get = [&](const char *key, const char *fallback) -> std::string {
        auto it = values.find(key);
        return it == values.end() ? fallback : it->second;
    };
    auto get_int = [&](const char *key, int fallback, int min_v, int max_v) {
        const std::string v = get(key, "");
        if(v.empty())
            return fallback;
        const int n = atoi(v.c_str());
        if(n < min_v || n > max_v) {
            GSR_WARN("config: %s = %s is out of range (%d..%d), using %d", key, v.c_str(), min_v, max_v, fallback);
            return fallback;
        }
        return n;
    };

    Config c;
    const std::string out_folder = get("general.output_folder", "");
    c.output_folder = out_folder.empty() ? videos_dir() + L"\\GPU Screen Recorder" : to_wide(out_folder);
    c.game_folders = parse_bool(get("general.game_folders", "true"), true);
    c.container = lower(get("general.container", "mp4"));
    if(c.container != "mp4" && c.container != "mkv") {
        GSR_WARN("config: container must be mp4 or mkv, using mp4");
        c.container = "mp4";
    }
    c.notifications = parse_bool(get("general.notifications", "true"), true);
    c.sounds = parse_bool(get("general.sounds", "true"), true);
    c.replay_on_launch = parse_bool(get("general.replay_on_launch", "true"), true);
    c.check_updates = parse_bool(get("general.check_updates", "true"), true);

    c.monitor = get("capture.monitor", "focused");
    c.follow_focus = parse_bool(get("capture.follow_focus", "true"), true);
    c.fps = get_int("capture.fps", 60, 1, 500);
    const std::string res = lower(get("capture.resolution", "native"));
    if(res != "native" && !res.empty()) {
        int w = 0, h = 0;
        if(sscanf_s(res.c_str(), "%dx%d", &w, &h) == 2 && w >= 64 && h >= 64 && w <= 8192 && h <= 8192) {
            c.width = w & ~1;
            c.height = h & ~1;
        } else {
            GSR_WARN("config: resolution '%s' not understood, using native", res.c_str());
        }
    }
    c.cursor = parse_bool(get("capture.cursor", "true"), true);

    const std::string codec = lower(get("video.codec", "h264"));
    if(codec == "hevc" || codec == "h265") c.codec = VideoCodec::HEVC;
    else if(codec == "av1") c.codec = VideoCodec::AV1;
    else c.codec = VideoCodec::H264;

    const std::string bm = lower(get("video.bitrate_mode", "cbr"));
    c.bitrate_mode = bm == "vbr" ? BitrateMode::VBR : bm == "qp" ? BitrateMode::QP : BitrateMode::CBR;
    c.bitrate_kbps = get_int("video.bitrate_kbps", 40000, 500, 500000);
    const std::string q = lower(get("video.quality", "very_high"));
    c.quality = q == "medium" ? VideoQuality::Medium : q == "high" ? VideoQuality::High : q == "ultra" ? VideoQuality::Ultra : VideoQuality::VeryHigh;
    c.keyint = atof(get("video.keyint", "2").c_str());
    if(c.keyint < 0.5 || c.keyint > 30.0)
        c.keyint = 2.0;
    c.tune = lower(get("video.tune", "performance")) == "quality" ? Tune::Quality : Tune::Performance;

    for(int i = 1; i <= 8; ++i) {
        const std::string key = "audio.track" + std::to_string(i);
        const std::string v = get(key.c_str(), i == 1 ? "default_output" : "");
        if(v.empty())
            continue;
        AudioTrackConfig track;
        std::stringstream ss(v);
        std::string src;
        while(std::getline(ss, src, '|')) {
            src = trim(src);
            if(!src.empty())
                track.sources.push_back(src);
        }
        if(!track.sources.empty())
            c.audio_tracks.push_back(track);
    }
    c.audio_mix_track = parse_bool(get("audio.mix_track", "true"), true);
    c.audio_bitrate_kbps = get_int("audio.bitrate_kbps", 160, 32, 512);
    c.audio_offset_ms = get_int("audio.offset_ms", 0, -1000, 1000);

    c.replay_seconds = get_int("replay.seconds", 300, 5, 3 * 60 * 60);
    c.replay_on_disk = lower(get("replay.storage", "ram")) == "disk";
    const std::string replay_folder = get("replay.folder", "");
    c.replay_folder = replay_folder.empty() ? local_app_data_dir() + L"\\ReplayBuffer" : to_wide(replay_folder);

    c.hk_save_replay       = parse_hotkey(get("hotkeys.save_replay", "Alt+F10"));
    c.hk_save_replay_1min  = parse_hotkey(get("hotkeys.save_replay_1min", "Alt+F11"));
    c.hk_save_replay_10min = parse_hotkey(get("hotkeys.save_replay_10min", "Alt+F12"));
    c.hk_toggle_replay     = parse_hotkey(get("hotkeys.toggle_replay", "Alt+Shift+F10"));
    c.hk_toggle_record     = parse_hotkey(get("hotkeys.toggle_record", "Alt+F9"));
    c.gamebar_shortcuts    = parse_bool(get("hotkeys.gamebar_shortcuts", "true"), true);

    c.overlay_enabled = parse_bool(get("overlay.enabled", "true"), true);
    const std::string corner = lower(get("overlay.corner", "top_right"));
    c.overlay_corner = corner == "top_left" ? OverlayCorner::TopLeft : corner == "bottom_left" ? OverlayCorner::BottomLeft :
                       corner == "bottom_right" ? OverlayCorner::BottomRight : OverlayCorner::TopRight;
    c.overlay_offset_x = get_int("overlay.offset_x", 16, 0, 4000);
    c.overlay_offset_y = get_int("overlay.offset_y", 16, 0, 4000);
    return c;
}

bool save_audio_settings(const std::wstring &path, const std::vector<AudioTrackConfig> &tracks, bool mix_track) {
    std::vector<std::string> lines;
    {
        std::ifstream in(path, std::ios::binary);
        std::string line;
        while(std::getline(in, line)) {
            if(!line.empty() && line.back() == '\r')
                line.pop_back();
            lines.push_back(line);
        }
    }

    std::vector<std::string> fresh;
    for(size_t i = 0; i < tracks.size(); ++i) {
        std::string joined;
        for(const std::string &s : tracks[i].sources)
            joined += (joined.empty() ? "" : "|") + s;
        fresh.push_back("track" + std::to_string(i + 1) + " = " + joined);
    }
    // An empty track1 means "no audio" (otherwise track1 defaults to desktop audio).
    if(tracks.empty())
        fresh.push_back("track1 =");
    fresh.push_back(std::string("mix_track = ") + (mix_track ? "true" : "false"));

    std::vector<std::string> out;
    std::string section;
    bool inserted = false;
    for(const std::string &raw : lines) {
        const std::string t = lower(trim(raw));
        if(!t.empty() && t.front() == '[' && t.back() == ']') {
            section = trim(t.substr(1, t.size() - 2));
            out.push_back(raw);
            if(section == "audio" && !inserted) {
                out.insert(out.end(), fresh.begin(), fresh.end());
                inserted = true;
            }
            continue;
        }
        if(section == "audio" && !t.empty() && t[0] != ';') {
            const std::string key = trim(t.substr(0, t.find('=')));
            if((key.rfind("track", 0) == 0 && key.size() > 5 && isdigit((unsigned char)key[5])) || key == "mix_track")
                continue; // replaced by |fresh|
        }
        out.push_back(raw);
    }
    if(!inserted) {
        out.push_back("");
        out.push_back("[audio]");
        out.insert(out.end(), fresh.begin(), fresh.end());
    }

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    for(const std::string &l : out)
        file << l << "\r\n";
    return file.good();
}

} // namespace gsr
