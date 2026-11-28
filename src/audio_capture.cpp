#include "audio_capture.h"
#include "util.h"

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <avrt.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>

extern "C" {
#include <libswresample/swresample.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
}

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "avrt.lib")

namespace gsr {

using Microsoft::WRL::ComPtr;

static constexpr double kMixLatency = 0.040;            // tracks run this far behind real time
static constexpr size_t kRingFrames = kAudioSampleRate * 2; // 2 s per source

// ---------------------------------------------------------------------------
// Device lookup
// ---------------------------------------------------------------------------

static std::wstring device_friendly_name(IMMDevice *device) {
    ComPtr<IPropertyStore> props;
    std::wstring name;
    if(SUCCEEDED(device->OpenPropertyStore(STGM_READ, &props))) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if(SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR)
            name = pv.pwszVal;
        PropVariantClear(&pv);
    }
    return name;
}

static std::wstring device_id(IMMDevice *device) {
    LPWSTR id = nullptr;
    std::wstring result;
    if(SUCCEEDED(device->GetId(&id)) && id)
        result = id;
    CoTaskMemFree(id);
    return result;
}

// Finds the device for a source name. |loopback| tells whether it's an output
// device (recorded by loopback) or an input device.
static ComPtr<IMMDevice> find_device(IMMDeviceEnumerator *enumerator, const std::string &name, bool *loopback) {
    ComPtr<IMMDevice> device;
    if(name == "default_output") {
        *loopback = true;
        enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        return device;
    }
    if(name == "default_input") {
        *loopback = false;
        enumerator->GetDefaultAudioEndpoint(eCapture, eConsole, &device);
        return device;
    }

    std::wstring wanted = to_wide(name);
    std::transform(wanted.begin(), wanted.end(), wanted.begin(), ::towlower);
    for(EDataFlow flow : { eCapture, eRender }) {
        ComPtr<IMMDeviceCollection> devices;
        if(FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &devices)))
            continue;
        UINT count = 0;
        devices->GetCount(&count);
        for(UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> d;
            if(FAILED(devices->Item(i, &d)))
                continue;
            std::wstring friendly = device_friendly_name(d.Get());
            std::transform(friendly.begin(), friendly.end(), friendly.begin(), ::towlower);
            if(friendly.find(wanted) != std::wstring::npos) {
                *loopback = flow == eRender;
                return d;
            }
        }
    }
    return nullptr;
}

void log_audio_devices() {
    ComPtr<IMMDeviceEnumerator> enumerator;
    if(FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))))
        return;
    for(EDataFlow flow : { eRender, eCapture }) {
        ComPtr<IMMDeviceCollection> devices;
        if(FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &devices)))
            continue;
        UINT count = 0;
        devices->GetCount(&count);
        for(UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> d;
            if(SUCCEEDED(devices->Item(i, &d)))
                GSR_INFO("audio device (%s): %s", flow == eRender ? "output" : "input", to_utf8(device_friendly_name(d.Get())).c_str());
        }
    }
}

// ---------------------------------------------------------------------------
// AudioSource
// ---------------------------------------------------------------------------

AudioSource::AudioSource(std::string name) : name_(std::move(name)), ring_(kRingFrames * kAudioChannels, 0.0f) {}

AudioSource::~AudioSource() {
    stop();
}

void AudioSource::start() {
    if(running_)
        return;
    running_ = true;
    thread_ = std::thread(&AudioSource::thread_main, this);
}

void AudioSource::stop() {
    running_ = false;
    if(thread_.joinable())
        thread_.join();
}

void AudioSource::flush() {
    std::lock_guard<std::mutex> lock(mutex_);
    read_pos_ = 0;
    available_ = 0;
    starving_ = true;
    frac_ = 0.0;
    drift_integral_ = 0.0;
}

void AudioSource::push(const float *in, int frames) {
    std::lock_guard<std::mutex> lock(mutex_);
    for(int i = 0; i < frames; ++i) {
        if(available_ == kRingFrames) { // full: drop the oldest frame
            read_pos_ = (read_pos_ + 1) % kRingFrames;
            --available_;
        }
        const size_t write_pos = (read_pos_ + available_) % kRingFrames;
        ring_[write_pos * 2] = in[i * 2];
        ring_[write_pos * 2 + 1] = in[i * 2 + 1];
        ++available_;
    }
}

void AudioSource::pull(float *out, int frames, int prime_frames) {
    std::lock_guard<std::mutex> lock(mutex_);

    // Once a minute: how far the device clock is from ours, for the log.
    const double now = clock_seconds();
    if(stats_time_ == 0.0)
        stats_time_ = now;
    if(now - stats_time_ >= 60.0) {
        GSR_INFO("audio: '%s' buffer %.0f ms, clock drift %+.0f ppm, %d dropout(s), %.0f ms dropped in the last minute",
                 name_.c_str(), available_ * 1000.0 / kAudioSampleRate, stats_pulls_ ? (stats_ratio_sum_ / stats_pulls_ - 1.0) * 1e6 : 0.0,
                 stats_starved_, stats_dropped_ * 1000.0 / kAudioSampleRate);
        stats_time_ = now;
        stats_ratio_sum_ = 0.0;
        stats_pulls_ = stats_starved_ = 0;
        stats_dropped_ = 0;
    }

    if(starving_) {
        if(available_ < (size_t)prime_frames) {
            std::fill(out, out + frames * 2, 0.0f);
            return;
        }
        starving_ = false;
        frac_ = 0.0;
    }

    // Clock drift compensation. The device's sample clock and the PC clock never
    // tick at exactly the same rate (USB headsets are often 100+ ppm off), so the
    // buffer slowly fills or drains. Read slightly faster or slower (at most
    // 0.5%, inaudible) to hold it at |prime_frames|, which keeps audio and video
    // in sync over hours instead of drifting until a hard skip.
    // PI controller: the integral term learns the device's steady drift, so the
    // buffer settles exactly on target instead of a drift-sized offset.
    const double error_seconds = ((double)available_ - prime_frames) / kAudioSampleRate;
    drift_integral_ = std::clamp(drift_integral_ + error_seconds * ((double)frames / kAudioSampleRate), -0.5, 0.5);
    const double ratio = 1.0 + std::clamp(error_seconds * 0.1 + drift_integral_ * 0.01, -0.005, 0.005);
    stats_ratio_sum_ += ratio;
    ++stats_pulls_;

    // Linear interpolation between neighbouring input frames.
    const double needed = frac_ + frames * ratio + 1.0;
    if((double)available_ >= needed) {
        for(int i = 0; i < frames; ++i) {
            const double pos = frac_ + i * ratio;
            const size_t idx = (size_t)pos;
            const float t = (float)(pos - (double)idx);
            const size_t a = (read_pos_ + idx) % kRingFrames, b = (read_pos_ + idx + 1) % kRingFrames;
            out[i * 2]     = ring_[a * 2]     + (ring_[b * 2]     - ring_[a * 2])     * t;
            out[i * 2 + 1] = ring_[a * 2 + 1] + (ring_[b * 2 + 1] - ring_[a * 2 + 1]) * t;
        }
        const double end_pos = frac_ + frames * ratio;
        const size_t consumed = (size_t)end_pos;
        frac_ = end_pos - (double)consumed;
        read_pos_ = (read_pos_ + consumed) % kRingFrames;
        available_ -= consumed;
    } else {
        // Ran dry (loopback while nothing plays, or a device hiccup): play what is
        // left, then silence until the buffer is primed again.
        const size_t n = std::min(available_, (size_t)frames);
        for(size_t i = 0; i < n; ++i) {
            const size_t pos = (read_pos_ + i) % kRingFrames;
            out[i * 2] = ring_[pos * 2];
            out[i * 2 + 1] = ring_[pos * 2 + 1];
        }
        std::fill(out + n * 2, out + frames * 2, 0.0f);
        read_pos_ = (read_pos_ + n) % kRingFrames;
        available_ -= n;
        starving_ = true;
        ++stats_starved_;
    }

    // Safety net for big jumps the slow correction can't catch (device hiccup
    // that delivered a burst): drop down to the target.
    if(available_ > (size_t)prime_frames + kAudioSampleRate / 2) {
        const size_t drop = available_ - (size_t)prime_frames;
        read_pos_ = (read_pos_ + drop) % kRingFrames;
        available_ -= drop;
        stats_dropped_ += (double)drop;
    }
}

// Sample format of a WASAPI mix format, for swresample.
static AVSampleFormat wave_sample_format(const WAVEFORMATEX *wfx, bool *is_24bit) {
    *is_24bit = false;
    bool is_float = wfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if(wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        const WAVEFORMATEXTENSIBLE *ext = (const WAVEFORMATEXTENSIBLE*)wfx;
        is_float = IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) != 0;
    }
    if(is_float)
        return wfx->wBitsPerSample == 64 ? AV_SAMPLE_FMT_DBL : AV_SAMPLE_FMT_FLT;
    switch(wfx->wBitsPerSample) {
        case 16: return AV_SAMPLE_FMT_S16;
        case 24: *is_24bit = true; return AV_SAMPLE_FMT_S32; // widened by hand below
        case 32: return AV_SAMPLE_FMT_S32;
        case 8:  return AV_SAMPLE_FMT_U8;
    }
    return AV_SAMPLE_FMT_NONE;
}

void AudioSource::thread_main() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    DWORD task_index = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW(L"Audio", &task_index);

    if(is_process_loopback_source(name_)) {
        run_process_loopback();
        if(mmcss)
            AvRevertMmThreadCharacteristics(mmcss);
        CoUninitialize();
        return;
    }

    bool logged_missing = false;
    while(running_) {
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        ComPtr<IAudioClient> client;
        ComPtr<IAudioCaptureClient> capture;
        WAVEFORMATEX *wfx = nullptr;
        SwrContext *swr = nullptr;
        bool loopback = false;
        std::wstring opened_id;

        auto cleanup = [&] {
            if(client) client->Stop();
            swr_free(&swr);
            CoTaskMemFree(wfx);
            wfx = nullptr;
        };

        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator));
        if(SUCCEEDED(hr))
            device = find_device(enumerator.Get(), name_, &loopback);
        if(!device) {
            if(!logged_missing)
                GSR_WARN("audio: no device matches '%s' (recording silence until it appears)", name_.c_str());
            logged_missing = true;
            for(int i = 0; i < 20 && running_; ++i) Sleep(100);
            continue;
        }
        opened_id = device_id(device.Get());

        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)client.GetAddressOf());
        if(SUCCEEDED(hr))
            hr = client->GetMixFormat(&wfx);
        if(SUCCEEDED(hr))
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0, 1000000 /* 100 ms */, 0, wfx, nullptr);
        if(SUCCEEDED(hr))
            hr = client->GetService(IID_PPV_ARGS(&capture));

        bool is_24bit = false;
        AVSampleFormat in_fmt = SUCCEEDED(hr) ? wave_sample_format(wfx, &is_24bit) : AV_SAMPLE_FMT_NONE;
        if(SUCCEEDED(hr) && in_fmt == AV_SAMPLE_FMT_NONE) {
            GSR_ERROR("audio: '%s' uses an unsupported sample format", name_.c_str());
            hr = E_FAIL;
        }

        if(SUCCEEDED(hr)) {
            AVChannelLayout in_layout = {};
            DWORD mask = 0;
            if(wfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
                mask = ((WAVEFORMATEXTENSIBLE*)wfx)->dwChannelMask;
            if(mask == 0 || av_channel_layout_from_mask(&in_layout, mask) < 0 || in_layout.nb_channels != wfx->nChannels)
                av_channel_layout_default(&in_layout, wfx->nChannels);
            AVChannelLayout out_layout = AV_CHANNEL_LAYOUT_STEREO;
            if(swr_alloc_set_opts2(&swr, &out_layout, AV_SAMPLE_FMT_FLT, kAudioSampleRate, &in_layout, in_fmt, (int)wfx->nSamplesPerSec, 0, nullptr) < 0 || swr_init(swr) < 0) {
                GSR_ERROR("audio: failed to set up conversion for '%s'", name_.c_str());
                hr = E_FAIL;
            }
            av_channel_layout_uninit(&in_layout);
        }

        if(SUCCEEDED(hr))
            hr = client->Start();

        if(FAILED(hr)) {
            GSR_ERROR("audio: failed to open '%s' (%s), retrying", name_.c_str(), hr_str(hr).c_str());
            cleanup();
            for(int i = 0; i < 20 && running_; ++i) Sleep(100);
            continue;
        }

        GSR_INFO("audio: '%s' -> %s (%s, %lu Hz, %u ch)", name_.c_str(), to_utf8(device_friendly_name(device.Get())).c_str(),
                 loopback ? "loopback" : "capture", (unsigned long)wfx->nSamplesPerSec, (unsigned)wfx->nChannels);
        logged_missing = false;

        std::vector<float> converted;
        std::vector<int32_t> widened;
        std::vector<uint8_t> silence;
        double next_default_check = clock_seconds() + 1.0;
        const bool follows_default = name_ == "default_output" || name_ == "default_input";

        while(running_) {
            Sleep(5);
            UINT32 packet_frames = 0;
            hr = capture->GetNextPacketSize(&packet_frames);
            while(SUCCEEDED(hr) && packet_frames > 0) {
                BYTE *data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if(FAILED(hr))
                    break;

                const uint8_t *input = data;
                if(flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    silence.assign((size_t)frames * wfx->nBlockAlign, 0);
                    input = silence.data();
                } else if(is_24bit) {
                    widened.resize((size_t)frames * wfx->nChannels);
                    const int container = wfx->nBlockAlign / wfx->nChannels; // usually 3
                    for(size_t s = 0; s < widened.size(); ++s) {
                        const uint8_t *p = data + s * container;
                        widened[s] = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24);
                    }
                    input = (const uint8_t*)widened.data();
                }

                const int out_max = swr_get_out_samples(swr, (int)frames);
                converted.resize((size_t)std::max(out_max, 0) * 2 + 2);
                uint8_t *out_planes[1] = { (uint8_t*)converted.data() };
                const uint8_t *in_planes[1] = { input };
                const int out_frames = swr_convert(swr, out_planes, out_max, in_planes, (int)frames);
                capture->ReleaseBuffer(frames);
                if(out_frames > 0)
                    push(converted.data(), out_frames);

                hr = capture->GetNextPacketSize(&packet_frames);
            }

            if(FAILED(hr)) {
                // AUDCLNT_E_DEVICE_INVALIDATED: unplugged or format changed.
                GSR_INFO("audio: '%s' device lost (%s), reopening", name_.c_str(), hr_str(hr).c_str());
                break;
            }

            // Follow the Windows default device (switching to headphones etc.).
            if(follows_default && clock_seconds() >= next_default_check) {
                next_default_check = clock_seconds() + 1.0;
                ComPtr<IMMDevice> current;
                if(SUCCEEDED(enumerator->GetDefaultAudioEndpoint(loopback ? eRender : eCapture, eConsole, &current)) && device_id(current.Get()) != opened_id) {
                    GSR_INFO("audio: default %s device changed, switching", loopback ? "output" : "input");
                    break;
                }
            }
        }
        cleanup();
    }

    if(mmcss)
        AvRevertMmThreadCharacteristics(mmcss);
    CoUninitialize();
}

// ---------------------------------------------------------------------------
// AudioTrack
// ---------------------------------------------------------------------------

AudioTrack::~AudioTrack() {
    stop();
    for(auto &s : sources_)
        s->stop();
    av_packet_free(&packet_);
    av_frame_free(&frame_);
    avcodec_free_context(&codec_context_);
}

std::string AudioTrack::title() const {
    std::string t;
    for(const std::string &s : config_.sources) {
        if(!t.empty()) t += " + ";
        t += source_display_name(s);
    }
    return t;
}

bool AudioTrack::init(const AudioTrackConfig &config, int stream_index, int bitrate_kbps) {
    config_ = config;
    stream_index_ = stream_index;

    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if(!codec) {
        GSR_ERROR("audio: FFmpeg has no AAC encoder");
        return false;
    }
    codec_context_ = avcodec_alloc_context3(codec);
    codec_context_->sample_fmt = AV_SAMPLE_FMT_FLTP;
    codec_context_->sample_rate = kAudioSampleRate;
    AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
    av_channel_layout_copy(&codec_context_->ch_layout, &stereo);
    codec_context_->bit_rate = (int64_t)bitrate_kbps * 1000;
    codec_context_->time_base = { 1, kAudioSampleRate };
    codec_context_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    const int ret = avcodec_open2(codec_context_, codec, nullptr);
    if(ret < 0) {
        GSR_ERROR("audio: could not open AAC encoder: %s", av_err(ret).c_str());
        return false;
    }

    frame_ = av_frame_alloc();
    frame_->format = codec_context_->sample_fmt;
    frame_->nb_samples = codec_context_->frame_size;
    frame_->sample_rate = kAudioSampleRate;
    av_channel_layout_copy(&frame_->ch_layout, &codec_context_->ch_layout);
    if(av_frame_get_buffer(frame_, 0) < 0)
        return false;
    packet_ = av_packet_alloc();

    for(const std::string &name : config.sources)
        sources_.push_back(std::make_unique<AudioSource>(name));
    return true;
}

void AudioTrack::start_sources() {
    for(auto &s : sources_)
        s->start();
}

void AudioTrack::start(PacketRouter *router, double start_time, int offset_ms) {
    router_ = router;
    start_time_ = start_time;
    offset_samples_ = (int64_t)offset_ms * kAudioSampleRate / 1000;
    for(auto &s : sources_)
        s->flush();
    running_ = true;
    thread_ = std::thread(&AudioTrack::thread_main, this);
}

void AudioTrack::stop() {
    if(!running_)
        return;
    running_ = false;
    if(thread_.joinable())
        thread_.join();
}

void AudioTrack::encode_frame(const float *mixed, int64_t pts) {
    if(av_frame_make_writable(frame_) < 0)
        return;
    float *left = (float*)frame_->data[0];
    float *right = (float*)frame_->data[1];
    for(int i = 0; i < frame_->nb_samples; ++i) {
        left[i] = mixed[i * 2];
        right[i] = mixed[i * 2 + 1];
    }
    frame_->pts = pts;
    if(avcodec_send_frame(codec_context_, frame_) < 0) {
        GSR_ERROR("audio: failed to encode a frame");
        return;
    }
    drain();
}

void AudioTrack::drain() {
    while(avcodec_receive_packet(codec_context_, packet_) == 0) {
        router_->push(packet_, stream_index_, codec_context_->frame_size);
        av_packet_unref(packet_);
    }
}

// Upstream audio_device_thread / amix_thread, reworked: instead of encoding
// whenever the device delivers and patching gaps afterwards, the track produces
// exactly sample_rate/frame_size frames per second of recording clock, taking
// what each source has and silence for the rest.
void AudioTrack::thread_main() {
    const int frame_size = codec_context_->frame_size;
    const double period = (double)frame_size / kAudioSampleRate;
    const int prime_frames = (int)((kMixLatency + period * 0.5) * kAudioSampleRate);
    std::vector<float> mixed((size_t)frame_size * 2), scratch((size_t)frame_size * 2);
    int64_t produced = 0;

    while(running_) {
        const double now = clock_seconds();
        const int64_t expected = (int64_t)std::floor((now - start_time_ - kMixLatency) / period);
        // Woken late (system hiccup): catch up, but never by more than 2 seconds.
        if(expected - produced > (int64_t)(2.0 / period))
            produced = expected - (int64_t)(2.0 / period);

        while(produced < expected && running_) {
            std::fill(mixed.begin(), mixed.end(), 0.0f);
            for(auto &source : sources_) {
                source->pull(scratch.data(), frame_size, prime_frames);
                for(size_t i = 0; i < mixed.size(); ++i)
                    mixed[i] += scratch[i];
            }
            if(sources_.size() > 1)
                for(float &s : mixed)
                    s = std::clamp(s, -1.0f, 1.0f);
            encode_frame(mixed.data(), produced * frame_size + offset_samples_);
            ++produced;
        }

        sleep_until(start_time_ + kMixLatency + (double)(produced + 1) * period);
    }

    avcodec_send_frame(codec_context_, nullptr);
    drain();
}

} // namespace gsr
