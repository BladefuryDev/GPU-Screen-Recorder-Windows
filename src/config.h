// Settings, loaded from %APPDATA%\GSR-Windows\config.ini.
// Defaults follow GPU Screen Recorder UI (upstream Config.cpp).
#pragma once

#include <string>
#include <vector>
#include <map>

namespace gsr {

enum class VideoCodec { H264, HEVC, AV1 };
enum class BitrateMode { CBR, VBR, QP };
// Upstream gsr_video_quality.
enum class VideoQuality { Medium, High, VeryHigh, Ultra };
enum class Tune { Performance, Quality };
// Where the on-screen status indicator sits (overlay.cpp).
enum class OverlayCorner { TopLeft, TopRight, BottomLeft, BottomRight };

struct Hotkey {
    unsigned modifiers = 0; // MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN
    unsigned vk = 0;        // 0 = unset
    std::string text;       // as written in the config, for messages
};

// One audio track: one or more sources mixed together (upstream "a|b" syntax).
struct AudioTrackConfig {
    std::vector<std::string> sources; // "default_output", "default_input" or a device name
};

struct Config {
    // [general]
    std::wstring output_folder;
    bool game_folders = true;          // Videos\<Game>\Replay_....mp4, like ShadowPlay
    std::string container = "mp4";     // mp4 | mkv
    bool notifications = true;
    bool sounds = true;
    bool replay_on_launch = true;
    bool check_updates = true;         // look for a newer release on GitHub at launch

    // [capture]
    std::string monitor = "focused";   // focused | primary | 1, 2, ... | \\.\DISPLAY2
    bool follow_focus = true;          // switch monitors mid-session when the game moves
    int fps = 60;
    int width = 0, height = 0;         // 0 = native size of the first monitor
    bool cursor = true;

    // [video]
    VideoCodec codec = VideoCodec::H264;
    BitrateMode bitrate_mode = BitrateMode::CBR;
    int bitrate_kbps = 40000;          // upstream UI default for replay
    VideoQuality quality = VideoQuality::VeryHigh;
    double keyint = 2.0;               // seconds between keyframes
    Tune tune = Tune::Performance;

    // [audio]
    std::vector<AudioTrackConfig> audio_tracks;
    // With 2+ tracks: put a mix of everything first, for players that only play track 1.
    bool audio_mix_track = true;
    int audio_bitrate_kbps = 160;
    int audio_offset_ms = 0;           // positive = audio later

    // [replay]
    int replay_seconds = 300;          // ShadowPlay default; upstream UI uses 60
    bool replay_on_disk = false;       // upstream -replay-storage disk: for PCs with little RAM
    std::wstring replay_folder;        // where the disk buffer lives (resolved, never empty)

    // [hotkeys]
    Hotkey hk_save_replay;
    Hotkey hk_save_replay_1min;
    Hotkey hk_save_replay_10min;
    Hotkey hk_toggle_replay;
    Hotkey hk_toggle_record;
    // Take over Game Bar's Win+Alt+G (save replay) and Win+Alt+R (record).
    bool gamebar_shortcuts = true;

    // [overlay] status indicator: ring = Instant Replay, ring + dot = recording
    bool overlay_enabled = true;
    OverlayCorner overlay_corner = OverlayCorner::TopRight;
    int overlay_offset_x = 16;         // from the corner's edges, in pixels at 100% scaling
    int overlay_offset_y = 16;
};

// Loads the config, writing a commented default file first if none exists.
// Problems are logged and the default for that key is kept.
Config load_config(const std::wstring &path);
std::wstring config_path();

// The file's raw values, "section.key" -> text (what the settings window edits).
std::map<std::string, std::string> read_config_values(const std::wstring &path);
// Writes the whole file from the documented template with these values filled
// in (missing keys keep their defaults; audio.track1..N become the track lines).
bool save_config_values(const std::wstring &path, const std::map<std::string, std::string> &values);

// Rewrites the trackN / mix_track lines of [audio] in the config file, keeping
// everything else (comments included). Used by the tray's Audio tracks menu.
bool save_audio_settings(const std::wstring &path, const std::vector<AudioTrackConfig> &tracks, bool mix_track);

const char *codec_name(VideoCodec c);

} // namespace gsr
