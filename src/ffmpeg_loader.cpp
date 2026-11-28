#include "ffmpeg_loader.h"
#include "util.h"

extern "C" {
#include <libavcodec/version_major.h>
}

namespace gsr {

// NVENC API versions the two FFmpeg builds were made with (nv-codec-headers).
static constexpr uint32_t kMainApi = (12u << 4) | 0u;   // n12.0: driver 522.25+
static constexpr uint32_t kLegacyApi = (11u << 4) | 1u; // n11.1: driver 471.41+

uint32_t nvenc_driver_api() {
    // nvEncodeAPI64.dll comes with the NVIDIA driver (System32).
    HMODULE nvenc = LoadLibraryExW(L"nvEncodeAPI64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!nvenc)
        return 0;
    using GetMaxVersionFn = int(WINAPI *)(uint32_t *);  // NvEncodeAPIGetMaxSupportedVersion
    const auto get_max = (GetMaxVersionFn)GetProcAddress(nvenc, "NvEncodeAPIGetMaxSupportedVersion");
    uint32_t version = 0;
    if(!get_max || get_max(&version) != 0)
        version = 0;
    FreeLibrary(nvenc);
    return version;
}

void prepare_ffmpeg() {
    const uint32_t api = nvenc_driver_api();
    if(!api)
        return; // no NVIDIA driver: AMD (AMF) or nothing to record with; the main build serves both
    const unsigned major = api >> 4, minor = api & 15;
    // GSR_TEST_LEGACY_FFMPEG=1 forces the legacy build (testing it on a new driver).
    const bool force_legacy = GetEnvironmentVariableW(L"GSR_TEST_LEGACY_FFMPEG", nullptr, 0) != 0;
    if(api >= kMainApi && !force_legacy) {
        GSR_INFO("ffmpeg: NVIDIA driver offers NVENC API %u.%u, using the main encoder build", major, minor);
        return;
    }
    if(api < kLegacyApi)
        GSR_WARN("ffmpeg: NVIDIA driver offers NVENC API %u.%u, too old for recording (needs driver 471.41 or newer)", major, minor);

    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    std::wstring path(exe);
    path.resize(path.find_last_of(L'\\') + 1);
    path += L"legacy\\avcodec-" + std::to_wstring(LIBAVCODEC_VERSION_MAJOR) + L".dll";
    // Its own imports (avutil) are already loaded by the exe, so they're shared.
    if(LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH))
        GSR_INFO("ffmpeg: NVIDIA driver offers NVENC API %u.%u, using the legacy encoder build (older cards and drivers)", major, minor);
    else
        GSR_WARN("ffmpeg: NVIDIA driver offers NVENC API %u.%u, but %s couldn't be loaded (error %lu); NVENC may not start",
                 major, minor, to_utf8(path).c_str(), GetLastError());
}

} // namespace gsr
