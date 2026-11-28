// Hardware video encoding through FFmpeg, fed D3D11 textures from the capture
// device (zero copy): NVENC on NVIDIA GPUs, AMF on AMD GPUs.
// Port of upstream src/recorder/video_codec.c and src/encoder/video/nvenc.c
// (upstream's AMD path is VAAPI on Linux; AMF is its Windows counterpart), with
// CUDA/OpenGL interop swapped for D3D11VA.
#pragma once

#include "config.h"
#include "util.h"

#include <d3d11.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
}

namespace gsr {

// Which hardware encoder family drives the recorded monitor's GPU.
enum class GpuVendor { NVIDIA, AMD, Other };

// From a DXGI adapter's PCI vendor ID.
GpuVendor gpu_vendor_from_pci(UINT vendor_id);
// "NVIDIA" / "AMD" / "Other", for messages.
const char *gpu_vendor_name(GpuVendor vendor);

class VideoEncoder {
public:
    VideoEncoder() = default;
    ~VideoEncoder();
    VideoEncoder(const VideoEncoder&) = delete;
    VideoEncoder &operator=(const VideoEncoder&) = delete;

    // Opens the configured codec on |vendor|'s encoder; falls back to H.264 if
    // that fails (logged).
    bool init(ID3D11Device *device, GpuVendor vendor, const Config &config, int width, int height);

    // Gets a fresh NV12 texture from the encoder's pool for the next image.
    // |slice| is the texture array index to draw into.
    bool new_frame(ID3D11Texture2D **texture, UINT *slice);

    // Sends the current frame with presentation time |pts| (in frames).
    // |force_keyframe| makes it an IDR (recording start).
    bool send(int64_t pts, bool force_keyframe);
    // Flushes the encoder at the end of the session.
    void send_flush();
    // Next encoded packet, or false when none is ready.
    bool receive(AVPacket *packet);

    bool has_frame() const { return have_frame_; }
    AVCodecContext *codec_context() const { return codec_context_; }
    VideoCodec codec() const { return codec_; }

private:
    bool open_codec(VideoCodec codec, const Config &config, int width, int height);
    void free_codec();

    AVBufferRef *device_ref_ = nullptr;
    AVBufferRef *frames_ref_ = nullptr;
    AVCodecContext *codec_context_ = nullptr;
    AVFrame *frame_ = nullptr;
    bool have_frame_ = false;
    VideoCodec codec_ = VideoCodec::H264;
    GpuVendor vendor_ = GpuVendor::NVIDIA;
};

} // namespace gsr
