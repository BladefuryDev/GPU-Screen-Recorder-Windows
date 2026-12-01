#include "recorder.h"

#include <avrt.h>
#include <cmath>
#include <algorithm>

namespace gsr {

Recorder::~Recorder() {
    stop();
}

bool Recorder::start(const Config &config, const RecorderCallbacks &callbacks, std::string *error) {
    config_ = config;
    callbacks_ = callbacks;
    auto fail = [&](const std::string &msg) {
        GSR_ERROR("%s", msg.c_str());
        if(error) *error = msg;
        return false;
    };

    MonitorInfo monitor;
    if(!find_monitor(config.monitor, monitor))
        return fail("No monitor found to record.");
    monitor_name_ = to_utf8(monitor.device_name);

    DXGI_ADAPTER_DESC1 adapter_desc = {};
    monitor.adapter->GetDesc1(&adapter_desc);
    const GpuVendor vendor = gpu_vendor_from_pci(adapter_desc.VendorId);
    if(vendor == GpuVendor::Other)
        return fail("Monitor " + monitor_name_ + " is driven by " + to_utf8(adapter_desc.Description) + ", but recording needs an NVIDIA or AMD GPU. Plug the monitor into that card or pick another monitor.");

    // One device for capture, colour conversion and encoding: frames never leave the GPU.
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    HRESULT hr = D3D11CreateDevice(monitor.adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                   D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                   levels, 2, D3D11_SDK_VERSION, &device_, nullptr, &context_);
    if(FAILED(hr))
        return fail("Could not create a Direct3D 11 device (" + hr_str(hr) + ").");

    ComPtr<ID3D10Multithread> multithread;
    if(SUCCEEDED(context_.As(&multithread)))
        multithread->SetMultithreadProtected(TRUE);
    // Ask the GPU scheduler to favour our (tiny) work when a game saturates the GPU.
    ComPtr<IDXGIDevice> dxgi_device;
    if(SUCCEEDED(device_.As(&dxgi_device)))
        dxgi_device->SetGPUThreadPriority(7);

    current_monitor_ = monitor.monitor;
    if(!capture_.init(device_.Get(), monitor, config.cursor))
        return fail("Could not capture monitor " + monitor_name_ + " (desktop duplication failed).");

    // Video size: configured, or the monitor's size as Windows shows it.
    if(config.width > 0 && config.height > 0) {
        width_ = config.width;
        height_ = config.height;
    } else {
        width_ = (monitor.rect.right - monitor.rect.left) & ~1;
        height_ = (monitor.rect.bottom - monitor.rect.top) & ~1;
        // Following the game across monitors: size the video for the biggest
        // monitor on this GPU, so the game's monitor is never scaled down.
        const bool follow = config.follow_focus && (config.monitor == "focused" || config.monitor.empty());
        if(follow) {
            for(const MonitorInfo &m : enumerate_monitors()) {
                DXGI_ADAPTER_DESC1 d = {};
                m.adapter->GetDesc1(&d);
                if(memcmp(&d.AdapterLuid, &adapter_desc.AdapterLuid, sizeof(LUID)) != 0)
                    continue;
                const int w = (m.rect.right - m.rect.left) & ~1, h = (m.rect.bottom - m.rect.top) & ~1;
                if((int64_t)w * h > (int64_t)width_ * height_) {
                    width_ = w;
                    height_ = h;
                }
            }
        }
    }

    if(!converter_.init(device_.Get(), width_, height_))
        return fail("The GPU's video processor is unavailable.");
    if(!video_.init(device_.Get(), vendor, config, width_, height_))
        return fail(vendor == GpuVendor::AMD ? "Could not start the AMD (AMF) encoder. Is the AMD driver up to date?"
                                             : "Could not start the NVIDIA (NVENC) encoder. Is the NVIDIA driver up to date?");

    // Audio tracks, optionally led by a mix of all of them (players that only
    // play track 1 still get everything; editors get the separate layers).
    std::vector<AudioTrackConfig> tracks = config.audio_tracks;
    if(config.audio_mix_track && tracks.size() > 1) {
        AudioTrackConfig mix;
        bool has_desktop = false;
        for(const auto &t : tracks)
            for(const auto &s : t.sources)
                has_desktop |= s == "default_output" || s.rfind("desktop_except:", 0) == 0;
        for(const auto &t : tracks) {
            for(const auto &s : t.sources) {
                // Apps are already part of desktop audio; adding them again would double them.
                if(has_desktop && s.rfind("app:", 0) == 0 && std::none_of(tracks.begin(), tracks.end(), [&](const AudioTrackConfig &o) {
                        return std::find(o.sources.begin(), o.sources.end(), "desktop_except:" + s.substr(4)) != o.sources.end(); }))
                    continue;
                if(std::find(mix.sources.begin(), mix.sources.end(), s) == mix.sources.end())
                    mix.sources.push_back(s);
            }
        }
        tracks.insert(tracks.begin(), mix);
    }

    std::vector<StreamDesc> streams;
    streams.push_back({ video_.codec_context(), "" });
    for(size_t i = 0; i < tracks.size(); ++i) {
        auto track = std::make_unique<AudioTrack>();
        if(!track->init(tracks[i], (int)i + 1, config.audio_bitrate_kbps))
            return fail("Could not start the audio encoder.");
        streams.push_back({ track->codec_context(), track->title() });
        audio_tracks_.push_back(std::move(track));
    }
    router_.init(streams);
    router_.set_replay_disk_folder(config.replay_on_disk ? config.replay_folder : std::wstring());

    // Open audio devices first; the clock starts once they are running.
    for(auto &t : audio_tracks_)
        t->start_sources();

    start_time_ = clock_seconds();
    running_ = true;
    for(auto &t : audio_tracks_)
        t->start(&router_, start_time_, config.audio_offset_ms);
    video_thread_ = std::thread(&Recorder::video_thread_main, this);

    GSR_INFO("session started: %s, %dx%d @ %d fps, %s, %zu audio track(s)", monitor_name_.c_str(), width_, height_, config.fps,
             codec_name(video_.codec()), audio_tracks_.size());
    return true;
}

// Upstream recorder_capture_and_encode_frame + recorder_sleep_until_next_frame.
void Recorder::video_thread_main() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    DWORD task_index = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Capture", &task_index);

    const double frame_time = 1.0 / config_.fps;
    const bool follow = config_.follow_focus && (config_.monitor == "focused" || config_.monitor.empty());
    int64_t pts_counter = 0;
    uint64_t converted_frame = (uint64_t)-1;
    double next_focus_check = 0.0;
    HMONITOR rejected_monitor = nullptr;
    int consecutive_failures = 0;
    AVPacket *packet = av_packet_alloc();
    double fps_window_start = clock_seconds();
    int frames_in_window = 0, new_images_in_window = 0;

    while(running_) {
        const double now = clock_seconds();

        // Follow the game to another monitor.
        if(follow && now >= next_focus_check) {
            next_focus_check = now + 0.5;
            const HMONITOR fg = foreground_monitor();
            if(fg != capture_.monitor() && fg != rejected_monitor) {
                for(const MonitorInfo &m : enumerate_monitors()) {
                    if(m.monitor != fg)
                        continue;
                    if(capture_.switch_monitor(m)) {
                        current_monitor_ = m.monitor;
                        converted_frame = (uint64_t)-1;
                        rejected_monitor = nullptr;
                    } else {
                        GSR_WARN("capture: %s is on another GPU, staying on %s", to_utf8(m.device_name).c_str(), monitor_name_.c_str());
                        rejected_monitor = fg;
                    }
                    break;
                }
            }
        }

        capture_.poll();

        const int64_t expected_frames = (int64_t)std::floor((clock_seconds() - start_time_) / frame_time);
        int64_t missed = expected_frames - pts_counter;
        if(missed >= 1) {
            // After a long stall (sleep, debugger) don't encode thousands of copies.
            if(missed > config_.fps * 2) {
                GSR_WARN("video: skipped %lld frames after a stall", (long long)(missed - 1));
                pts_counter = expected_frames - 1;
                missed = 1;
            }

            // New image on screen (or cursor moved): convert it into a fresh encoder texture.
            ID3D11Texture2D *src = capture_.frame();
            if(src && capture_.frame_counter() != converted_frame) {
                ID3D11Texture2D *dst = nullptr;
                UINT slice = 0;
                if(video_.new_frame(&dst, &slice) && converter_.convert(src, capture_.rotation(), dst, slice)) {
                    converted_frame = capture_.frame_counter();
                    ++new_images_in_window;
                }
            }

            if(video_.has_frame()) {
                for(int64_t i = 0; i < missed; ++i) {
                    const bool keyframe = force_keyframe_.exchange(false);
                    if(video_.send(pts_counter + i, keyframe)) {
                        consecutive_failures = 0;
                        while(video_.receive(packet)) {
                            router_.push(packet, kVideoStreamIndex, 1);
                            av_packet_unref(packet);
                        }
                    } else if(++consecutive_failures > config_.fps * 5) {
                        GSR_ERROR("video: encoder keeps failing, stopping the session");
                        if(callbacks_.fatal_error)
                            callbacks_.fatal_error("The video encoder stopped working.");
                        running_ = false;
                        break;
                    }
                    ++frames_in_window;
                }
            }
            pts_counter += missed;
        }

        if(clock_seconds() - fps_window_start >= 10.0) {
            GSR_INFO("video: %d frames encoded, %d new images in the last 10 s", frames_in_window, new_images_in_window);
            fps_window_start = clock_seconds();
            frames_in_window = new_images_in_window = 0;
        }

        sleep_until(start_time_ + (double)(pts_counter + 1) * frame_time);
    }

    // Drain the encoder so a running recording gets its last frames.
    video_.send_flush();
    while(video_.receive(packet)) {
        router_.push(packet, kVideoStreamIndex, 1);
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    if(mmcss)
        AvRevertMmThreadCharacteristics(mmcss);
}

void Recorder::stop() {
    if(!running_ && !video_thread_.joinable())
        return;
    running_ = false;
    if(video_thread_.joinable())
        video_thread_.join();
    for(auto &t : audio_tracks_)
        t->stop();

    std::shared_ptr<Recording> recording;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        recording = std::move(recording_);
    }
    if(recording) {
        router_.remove_recording(recording.get());
        const bool ok = recording->finish();
        if(!ok && !recording->has_started())
            DeleteFileW(recording->path().c_str());
        if(callbacks_.recording_stopped)
            callbacks_.recording_stopped(ok, ok ? recording->path() : L"");
    }

    if(replay_save_thread_.joinable())
        replay_save_thread_.join();
    for(auto &t : finish_threads_)
        if(t.joinable())
            t.join();
    finish_threads_.clear();
    router_.set_replay_seconds(0.0);
    GSR_INFO("session stopped");
}

void Recorder::set_replay_enabled(bool enabled) {
    // Upstream adds one keyframe interval so "last N seconds" always finds a keyframe.
    router_.set_replay_seconds(enabled ? config_.replay_seconds + config_.keyint + 1.0 : 0.0);
}

bool Recorder::replay_enabled() const {
    return router_.replay_enabled();
}

bool Recorder::save_replay(int seconds, const std::wstring &path) {
    if(!router_.replay_enabled() || replay_saving_)
        return false;
    if(replay_save_thread_.joinable())
        replay_save_thread_.join();

    std::vector<PacketPtr> packets = router_.snapshot();
    const double wanted = seconds > 0 ? std::min(seconds, config_.replay_seconds) + config_.keyint : 0.0;
    replay_saving_ = true;
    replay_save_thread_ = std::thread([this, packets = std::move(packets), wanted, path]() {
        double saved_seconds = 0.0;
        const bool ok = save_replay_to_file(packets, wanted, path, config_.container, router_.streams(), &saved_seconds);
        if(ok)
            GSR_INFO("replay saved: %s (%.1f s)", to_utf8(path).c_str(), saved_seconds);
        else
            DeleteFileW(path.c_str());
        replay_saving_ = false;
        if(callbacks_.replay_saved)
            callbacks_.replay_saved(ok, ok ? path : L"", saved_seconds);
    });
    return true;
}

bool Recorder::start_recording(const std::wstring &path) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    if(recording_ || !running_)
        return false;
    auto recording = std::make_shared<Recording>(path, config_.container, router_.streams());
    if(!recording->start())
        return false;
    router_.add_recording(recording);
    force_keyframe_ = true; // start right away instead of waiting up to keyint
    recording_ = recording;
    GSR_INFO("recording started: %s", to_utf8(path).c_str());
    return true;
}

void Recorder::stop_recording() {
    std::shared_ptr<Recording> recording;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        recording = std::move(recording_);
    }
    if(!recording)
        return;
    router_.remove_recording(recording.get());
    finish_recording_async(recording);
}

void Recorder::finish_recording_async(std::shared_ptr<Recording> recording) {
    finish_threads_.erase(std::remove_if(finish_threads_.begin(), finish_threads_.end(), [](std::thread &t) {
        return !t.joinable();
    }), finish_threads_.end());
    finish_threads_.emplace_back([this, recording]() {
        const bool ok = recording->finish();
        if(!ok && !recording->has_started())
            DeleteFileW(recording->path().c_str());
        GSR_INFO("recording %s: %s", ok ? "saved" : "failed", to_utf8(recording->path()).c_str());
        if(callbacks_.recording_stopped)
            callbacks_.recording_stopped(ok, ok ? recording->path() : L"");
    });
}

bool Recorder::recording() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return recording_ != nullptr;
}

std::wstring Recorder::recording_path() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return recording_ ? recording_->path() : L"";
}

} // namespace gsr
