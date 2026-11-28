// Audio with WASAPI. Replaces upstream's PulseAudio/PipeWire capture
// (src/sound.c, src/pipewire_audio.c); keeps the job of
// src/recorder/audio_capture.c: audio locked to the recording clock, silence
// filled in, several sources mixed into one track.
#pragma once

#include "config.h"
#include "packet_router.h"

#include <string>
#include <vector>
#include <memory>
#include <thread>
#include <mutex>
#include <atomic>

extern "C" {
#include <libavcodec/avcodec.h>
}

namespace gsr {

constexpr int kAudioSampleRate = 48000; // upstream GSR_AUDIO_SAMPLE_RATE
constexpr int kAudioChannels = 2;

// ---------------------------------------------------------------------------
// AudioSource: one WASAPI device, converted to 48 kHz stereo float
// ---------------------------------------------------------------------------

class AudioSource {
public:
    // |name|: "default_output" (loopback of what you hear), "default_input"
    // (default mic), part of a device's name, "app:Discord.exe" (only that
    // app) or "desktop_except:Discord.exe" (everything except that app).
    explicit AudioSource(std::string name);
    ~AudioSource();

    void start();
    void stop();

    // Drops anything buffered (called when the session clock starts).
    void flush();

    // Fills |out| with |frames| stereo frames (interleaved float). When the
    // source has nothing (loopback while the PC is silent) it writes silence.
    // After running dry it plays silence until |prime_frames| are buffered
    // again, so audio coming back doesn't stutter.
    void pull(float *out, int frames, int prime_frames);

    const std::string &name() const { return name_; }

private:
    void thread_main();
    void run_process_loopback(); // app_audio.cpp
    void push(const float *interleaved, int frames);

    std::string name_;
    std::thread thread_;
    std::atomic<bool> running_{false};

    std::mutex mutex_;
    std::vector<float> ring_;   // interleaved stereo
    size_t read_pos_ = 0;       // in frames
    size_t available_ = 0;      // in frames
    bool starving_ = true;
    double frac_ = 0.0;         // fractional read position (drift compensation)
    double drift_integral_ = 0.0;

    // Drift / dropout statistics, logged once a minute.
    double stats_time_ = 0.0;
    double stats_ratio_sum_ = 0.0;
    int stats_pulls_ = 0;
    int stats_starved_ = 0;
    double stats_dropped_ = 0.0;
};

// ---------------------------------------------------------------------------
// AudioTrack: sources mixed and encoded on the recording clock
// ---------------------------------------------------------------------------

class AudioTrack {
public:
    AudioTrack() = default;
    ~AudioTrack();

    // Opens the AAC encoder. |stream_index| = this track's stream in the file.
    bool init(const AudioTrackConfig &config, int stream_index, int bitrate_kbps);

    // Starts the sources early so devices are open before the clock starts.
    void start_sources();
    // Starts encoding. |start_time| = session clock origin (clock_seconds()).
    void start(PacketRouter *router, double start_time, int offset_ms);
    void stop();

    AVCodecContext *codec_context() const { return codec_context_; }
    std::string title() const;

private:
    void thread_main();
    void encode_frame(const float *mixed, int64_t pts);
    void drain();

    AudioTrackConfig config_;
    int stream_index_ = 1;
    AVCodecContext *codec_context_ = nullptr;
    AVFrame *frame_ = nullptr;
    AVPacket *packet_ = nullptr;
    std::vector<std::unique_ptr<AudioSource>> sources_;

    PacketRouter *router_ = nullptr;
    double start_time_ = 0.0;
    int64_t offset_samples_ = 0;
    std::thread thread_;
    std::atomic<bool> running_{false};
};

// Names of the audio devices Windows knows, for the log (helps fill in config).
void log_audio_devices();

// app_audio.cpp
// Friendly names of active output (or input) devices.
std::vector<std::string> list_audio_devices(bool outputs);
// Exe names of apps that currently have an audio session ("Discord.exe").
std::vector<std::string> list_audio_apps();
// "Desktop audio", "Microphone", "Discord", ... for a source name.
std::string source_display_name(const std::string &source);
bool is_process_loopback_source(const std::string &source);

} // namespace gsr
