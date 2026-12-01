// One capture + encode session. Port of upstream src/recorder/recorder.c:
// the same constant-frame-rate loop, replay buffer and "record while replay is
// running" support (upstream -ro), driven by method calls instead of signals.
#pragma once

#include "config.h"
#include "capture.h"
#include "color_convert.h"
#include "video_encoder.h"
#include "audio_capture.h"
#include "packet_router.h"

#include <functional>
#include <memory>
#include <thread>
#include <atomic>
#include <mutex>

namespace gsr {

struct RecorderCallbacks {
    // Called from worker threads. |path| is empty on failure.
    std::function<void(bool ok, const std::wstring &path, double seconds)> replay_saved;
    std::function<void(bool ok, const std::wstring &path)> recording_stopped;
    // The capture or encoder died mid-session.
    std::function<void(const std::string &message)> fatal_error;
};

class Recorder {
public:
    Recorder() = default;
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder &operator=(const Recorder&) = delete;

    // Opens the monitor, encoder and audio, then starts the session threads.
    bool start(const Config &config, const RecorderCallbacks &callbacks, std::string *error);
    void stop();

    // Instant Replay on/off without restarting the session (off drops the buffer).
    void set_replay_enabled(bool enabled);
    bool replay_enabled() const;

    // Saves the last |seconds| (0 = the whole buffer) to |path| on a worker thread.
    // Returns false if a save is already running or replay is off.
    bool save_replay(int seconds, const std::wstring &path);

    // Manual recording on top of whatever else is running.
    bool start_recording(const std::wstring &path);
    void stop_recording();
    bool recording() const;
    std::wstring recording_path() const;

    const std::string &monitor_name() const { return monitor_name_; }
    // The monitor being captured right now (changes when it follows the game).
    HMONITOR current_monitor() const { return current_monitor_.load(); }

private:
    void video_thread_main();
    void finish_recording_async(std::shared_ptr<Recording> recording);

    Config config_;
    RecorderCallbacks callbacks_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    DesktopCapture capture_;
    ColorConverter converter_;
    VideoEncoder video_;
    std::vector<std::unique_ptr<AudioTrack>> audio_tracks_;
    PacketRouter router_;
    int width_ = 0, height_ = 0;
    std::string monitor_name_;
    std::atomic<HMONITOR> current_monitor_{nullptr};

    double start_time_ = 0.0;
    std::thread video_thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> force_keyframe_{false};

    mutable std::mutex state_mutex_;
    std::shared_ptr<Recording> recording_;
    std::thread replay_save_thread_;
    std::atomic<bool> replay_saving_{false};
    std::vector<std::thread> finish_threads_;
};

} // namespace gsr
