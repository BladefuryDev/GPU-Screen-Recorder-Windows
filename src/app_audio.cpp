// Per-application audio (process loopback, Windows 10 2004+) and the device /
// app lists for the tray's Audio tracks menu. New for the Windows port:
// ShadowPlay had per-device tracks; per-app tracks go one step further.
#include "audio_capture.h"
#include "util.h"

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <audiopolicy.h>
#include <functiondiscoverykeys_devpkey.h>
#include <tlhelp32.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <algorithm>

#pragma comment(lib, "mmdevapi.lib")

namespace gsr {

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------

bool is_process_loopback_source(const std::string &source) {
    return source.rfind("app:", 0) == 0 || source.rfind("desktop_except:", 0) == 0;
}

static std::string exe_stem(const std::string &exe) {
    const size_t dot = exe.find_last_of('.');
    return dot == std::string::npos ? exe : exe.substr(0, dot);
}

std::string source_display_name(const std::string &s) {
    if(s == "default_output") return "Desktop audio";
    if(s == "default_input") return "Microphone";
    if(s.rfind("app:", 0) == 0) return exe_stem(s.substr(4));
    if(s.rfind("desktop_except:", 0) == 0) return "Desktop audio (without " + exe_stem(s.substr(15)) + ")";
    return s;
}

static std::wstring lower_w(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), ::towlower);
    return s;
}

// ---------------------------------------------------------------------------
// Lists for the menu
// ---------------------------------------------------------------------------

std::vector<std::string> list_audio_devices(bool outputs) {
    std::vector<std::string> names;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if(FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))))
        return names;
    ComPtr<IMMDeviceCollection> devices;
    if(FAILED(enumerator->EnumAudioEndpoints(outputs ? eRender : eCapture, DEVICE_STATE_ACTIVE, &devices)))
        return names;
    UINT count = 0;
    devices->GetCount(&count);
    for(UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> d;
        ComPtr<IPropertyStore> props;
        if(FAILED(devices->Item(i, &d)) || FAILED(d->OpenPropertyStore(STGM_READ, &props)))
            continue;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if(SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR)
            names.push_back(to_utf8(pv.pwszVal));
        PropVariantClear(&pv);
    }
    return names;
}

std::vector<std::string> list_audio_apps() {
    std::vector<std::string> apps;
    ComPtr<IMMDeviceEnumerator> enumerator;
    if(FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))))
        return apps;
    ComPtr<IMMDeviceCollection> devices;
    if(FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &devices)))
        return apps;

    const DWORD self = GetCurrentProcessId();
    UINT count = 0;
    devices->GetCount(&count);
    for(UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        ComPtr<IAudioSessionManager2> manager;
        ComPtr<IAudioSessionEnumerator> sessions;
        if(FAILED(devices->Item(i, &device)) ||
           FAILED(device->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**)manager.GetAddressOf())) ||
           FAILED(manager->GetSessionEnumerator(&sessions)))
            continue;
        int n = 0;
        sessions->GetCount(&n);
        for(int s = 0; s < n; ++s) {
            ComPtr<IAudioSessionControl> control;
            ComPtr<IAudioSessionControl2> control2;
            DWORD pid = 0;
            if(FAILED(sessions->GetSession(s, &control)) || FAILED(control.As(&control2)) || FAILED(control2->GetProcessId(&pid)))
                continue;
            if(pid == 0 || pid == self || control2->IsSystemSoundsSession() == S_OK)
                continue;
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if(!process)
                continue;
            wchar_t path[MAX_PATH * 2];
            DWORD len = MAX_PATH * 2;
            if(QueryFullProcessImageNameW(process, 0, path, &len)) {
                const std::wstring p(path, len);
                const std::string exe = to_utf8(p.substr(p.find_last_of(L"\\/") + 1));
                const bool dup = std::any_of(apps.begin(), apps.end(), [&](const std::string &a) { return _stricmp(a.c_str(), exe.c_str()) == 0; });
                if(!dup)
                    apps.push_back(exe);
            }
            CloseHandle(process);
        }
    }
    std::sort(apps.begin(), apps.end(), [](const std::string &a, const std::string &b) { return _stricmp(a.c_str(), b.c_str()) < 0; });
    return apps;
}

// ---------------------------------------------------------------------------
// Process loopback
// ---------------------------------------------------------------------------

// Root process of an app by exe name: the instance whose parent is not the
// same exe. Discord, browsers etc. play audio from child processes, and
// capturing the root's process tree includes them. 0 if not running.
static DWORD find_app_root_pid(const std::wstring &exe_name) {
    const std::wstring wanted = lower_w(exe_name);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if(snap == INVALID_HANDLE_VALUE)
        return 0;
    std::vector<std::pair<DWORD, DWORD>> matches; // pid, parent pid
    PROCESSENTRY32W pe = { sizeof(pe) };
    for(BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
        if(lower_w(pe.szExeFile) == wanted)
            matches.push_back({ pe.th32ProcessID, pe.th32ParentProcessID });
    }
    CloseHandle(snap);
    for(const auto &[pid, parent] : matches) {
        const bool parent_is_same_app = std::any_of(matches.begin(), matches.end(), [&](const auto &m) { return m.first == parent; });
        if(!parent_is_same_app)
            return pid;
    }
    return matches.empty() ? 0 : matches[0].first;
}

// ActivateAudioInterfaceAsync completion; agile (FtmBase) so any thread may call it.
class ActivationHandler : public Microsoft::WRL::RuntimeClass<
        Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
        Microsoft::WRL::FtmBase, IActivateAudioInterfaceCompletionHandler> {
public:
    ActivationHandler() { done = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~ActivationHandler() override { CloseHandle(done); }

    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation *op) override {
        HRESULT activate_hr = E_FAIL;
        ComPtr<IUnknown> unknown;
        result = op->GetActivateResult(&activate_hr, &unknown);
        if(SUCCEEDED(result))
            result = activate_hr;
        if(SUCCEEDED(result))
            result = unknown.As(&client);
        SetEvent(done);
        return S_OK;
    }

    HANDLE done = nullptr;
    HRESULT result = E_PENDING;
    ComPtr<IAudioClient> client;
};

// Captures one app's audio ("app:Discord.exe") or everything except one app
// ("desktop_except:Discord.exe"). Windows does the mixing and converts to
// 48 kHz stereo float for us. Follows the app when it quits and restarts.
void AudioSource::run_process_loopback() {
    const bool include = name_.rfind("app:", 0) == 0;
    const std::wstring exe = to_wide(name_.substr(name_.find(':') + 1));
    bool logged_waiting = false;

    while(running_) {
        DWORD pid = find_app_root_pid(exe);
        if(pid == 0) {
            if(include) {
                if(!logged_waiting)
                    GSR_INFO("audio: waiting for %s to start (silence until then)", to_utf8(exe).c_str());
                logged_waiting = true;
                for(int i = 0; i < 20 && running_; ++i) Sleep(100);
                continue;
            }
            pid = GetCurrentProcessId(); // the app isn't running: leave out only ourselves
        }
        logged_waiting = false;

        AUDIOCLIENT_ACTIVATION_PARAMS params = {};
        params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
        params.ProcessLoopbackParams.TargetProcessId = pid;
        params.ProcessLoopbackParams.ProcessLoopbackMode = include ? PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE
                                                                   : PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;
        PROPVARIANT pv = {};
        pv.vt = VT_BLOB;
        pv.blob.cbSize = sizeof(params);
        pv.blob.pBlobData = (BYTE*)&params;

        auto handler = Microsoft::WRL::Make<ActivationHandler>();
        ComPtr<IActivateAudioInterfaceAsyncOperation> op;
        HRESULT hr = ActivateAudioInterfaceAsync(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK, __uuidof(IAudioClient), &pv, handler.Get(), &op);
        if(SUCCEEDED(hr))
            hr = WaitForSingleObject(handler->done, 5000) == WAIT_OBJECT_0 ? handler->result : E_FAIL;

        WAVEFORMATEX fmt = {};
        fmt.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        fmt.nChannels = kAudioChannels;
        fmt.nSamplesPerSec = kAudioSampleRate;
        fmt.wBitsPerSample = 32;
        fmt.nBlockAlign = fmt.nChannels * fmt.wBitsPerSample / 8;
        fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;

        ComPtr<IAudioClient> client = handler->client;
        ComPtr<IAudioCaptureClient> capture;
        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if(SUCCEEDED(hr))
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                    AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM,
                                    1000000 /* 100 ms */, 0, &fmt, nullptr);
        if(SUCCEEDED(hr)) hr = client->SetEventHandle(event);
        if(SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&capture));
        if(SUCCEEDED(hr)) hr = client->Start();
        if(FAILED(hr)) {
            GSR_ERROR("audio: per-app capture for '%s' failed (%s); it needs Windows 10 version 2004 or newer", name_.c_str(), hr_str(hr).c_str());
            CloseHandle(event);
            for(int i = 0; i < 50 && running_; ++i) Sleep(100);
            continue;
        }
        GSR_INFO("audio: '%s' -> %s process tree %lu", name_.c_str(), include ? "only" : "everything except", (unsigned long)pid);

        HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
        double next_check = clock_seconds() + 2.0;
        std::vector<float> zeros;
        while(running_) {
            WaitForSingleObject(event, 20);
            UINT32 packet_frames = 0;
            hr = capture->GetNextPacketSize(&packet_frames);
            while(SUCCEEDED(hr) && packet_frames > 0) {
                BYTE *data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr);
                if(FAILED(hr))
                    break;
                if(flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                    zeros.assign((size_t)frames * kAudioChannels, 0.0f);
                    push(zeros.data(), (int)frames);
                } else {
                    push((const float*)data, (int)frames);
                }
                capture->ReleaseBuffer(frames);
                hr = capture->GetNextPacketSize(&packet_frames);
            }
            if(FAILED(hr)) {
                GSR_INFO("audio: '%s' capture lost (%s), reconnecting", name_.c_str(), hr_str(hr).c_str());
                break;
            }
            if(process && process != INVALID_HANDLE_VALUE && WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
                GSR_INFO("audio: %s exited", to_utf8(exe).c_str());
                break;
            }
            // App restarted, or (desktop_except) the left-out app just started: re-target.
            if(clock_seconds() >= next_check) {
                next_check = clock_seconds() + 2.0;
                const DWORD current = find_app_root_pid(exe);
                if(current != 0 && current != pid)
                    break;
            }
        }
        client->Stop();
        if(process)
            CloseHandle(process);
        CloseHandle(event);
    }
}

} // namespace gsr
