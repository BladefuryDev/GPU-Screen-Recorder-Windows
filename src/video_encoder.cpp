#include "video_encoder.h"

extern "C" {
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/opt.h>
}

namespace gsr {

// Upstream video_quality_to_h264_equivalent_qp.
static int quality_to_h264_qp(VideoQuality q) {
    switch(q) {
        case VideoQuality::Medium:   return 35;
        case VideoQuality::High:     return 30;
        case VideoQuality::VeryHigh: return 25;
        case VideoQuality::Ultra:    return 22;
    }
    return 22;
}

// Upstream video_quality_to_codec_quality_value: AV1 qp runs 0-255 on NVENC.
static int quality_to_codec_qp(VideoCodec codec, VideoQuality q) {
    const int qp = quality_to_h264_qp(q);
    return codec == VideoCodec::AV1 ? qp * 4 : qp;
}

static const char *encoder_name(VideoCodec codec, GpuVendor vendor) {
    const bool amd = vendor == GpuVendor::AMD;
    switch(codec) {
        case VideoCodec::HEVC: return amd ? "hevc_amf" : "hevc_nvenc";
        case VideoCodec::AV1:  return amd ? "av1_amf" : "av1_nvenc";
        default:               return amd ? "h264_amf" : "h264_nvenc";
    }
}

GpuVendor gpu_vendor_from_pci(UINT vendor_id) {
    switch(vendor_id) {
        case 0x10DE: return GpuVendor::NVIDIA;
        case 0x1002: case 0x1022: return GpuVendor::AMD;
        default: return GpuVendor::Other;
    }
}

const char *gpu_vendor_name(GpuVendor vendor) {
    return vendor == GpuVendor::NVIDIA ? "NVIDIA" : vendor == GpuVendor::AMD ? "AMD" : "Other";
}

// AMD AMF settings. Upstream drives AMD through VAAPI on Linux with the same
// quality table; AMF is the Windows equivalent. The constant-quality mode (vbr)
// becomes constant QP here: AMF's own quality-VBR level has no documented scale.
static void set_amf_options(AVCodecContext *c, AVDictionary **options, VideoCodec codec, const Config &config, int qp) {
    if(config.bitrate_mode == BitrateMode::CBR) {
        c->bit_rate = (int64_t)config.bitrate_kbps * 1000;
        c->rc_max_rate = c->bit_rate;
        c->rc_buffer_size = (int)c->bit_rate;
        av_dict_set(options, "rc", "cbr", 0);
        av_dict_set_int(options, "filler_data", 0, 0); // no padding up to the bitrate
    } else {
        av_dict_set(options, "rc", "cqp", 0);
        av_dict_set_int(options, "qp_i", qp, 0);
        av_dict_set_int(options, "qp_p", qp, 0);
        if(codec == VideoCodec::H264)
            av_dict_set_int(options, "qp_b", qp, 0);
    }
    // Performance: the low-latency use case on the balanced preset (the game keeps
    // the GPU busy). Quality: the transcoding use case on the quality preset.
    const bool quality = config.tune == Tune::Quality;
    av_dict_set(options, "usage", quality ? "transcoding" : "lowlatency", 0);
    av_dict_set(options, "quality", quality ? "quality" : "balanced", 0);
    av_dict_set_int(options, "forced_idr", 1, 0); // keyframe requests become IDRs (recording start)
    av_dict_set_int(options, "bf", 0, 0);
}

VideoEncoder::~VideoEncoder() {
    free_codec();
    av_frame_free(&frame_);
    av_buffer_unref(&frames_ref_);
    av_buffer_unref(&device_ref_);
}

bool VideoEncoder::init(ID3D11Device *device, GpuVendor vendor, const Config &config, int width, int height) {
    vendor_ = vendor;
    // AMF may read its input through shader views; NVENC only needs render targets.
    const UINT bind_flags = D3D11_BIND_RENDER_TARGET | (vendor == GpuVendor::AMD ? D3D11_BIND_SHADER_RESOURCE : 0);
    // FFmpeg device context wrapping our capture device, so encoder input
    // textures live on the same GPU device as the captured desktop.
    device_ref_ = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if(!device_ref_) {
        GSR_ERROR("encoder: failed to allocate D3D11VA device context");
        return false;
    }
    AVHWDeviceContext *device_ctx = (AVHWDeviceContext*)device_ref_->data;
    AVD3D11VADeviceContext *d3d11_ctx = (AVD3D11VADeviceContext*)device_ctx->hwctx;
    device->AddRef(); // FFmpeg releases it when the context is freed
    d3d11_ctx->device = device;
    int ret = av_hwdevice_ctx_init(device_ref_);
    if(ret < 0) {
        GSR_ERROR("encoder: av_hwdevice_ctx_init failed: %s", av_err(ret).c_str());
        return false;
    }

    // NV12 frame pool. Textures are allocated one by one as needed (no fixed
    // array, so the encoder holding frames can't exhaust the pool), with
    // RENDER_TARGET so the video processor can draw into them.
    frames_ref_ = av_hwframe_ctx_alloc(device_ref_);
    if(!frames_ref_)
        return false;
    AVHWFramesContext *frames_ctx = (AVHWFramesContext*)frames_ref_->data;
    frames_ctx->format = AV_PIX_FMT_D3D11;
    frames_ctx->sw_format = AV_PIX_FMT_NV12;
    frames_ctx->width = width;
    frames_ctx->height = height;
    frames_ctx->initial_pool_size = 0;
    AVD3D11VAFramesContext *d3d11_frames = (AVD3D11VAFramesContext*)frames_ctx->hwctx;
    d3d11_frames->BindFlags = bind_flags;
    ret = av_hwframe_ctx_init(frames_ref_);
    if(ret < 0) {
        // Older FFmpeg: dynamic pools unsupported, use a fixed texture array.
        av_buffer_unref(&frames_ref_);
        frames_ref_ = av_hwframe_ctx_alloc(device_ref_);
        frames_ctx = (AVHWFramesContext*)frames_ref_->data;
        frames_ctx->format = AV_PIX_FMT_D3D11;
        frames_ctx->sw_format = AV_PIX_FMT_NV12;
        frames_ctx->width = width;
        frames_ctx->height = height;
        frames_ctx->initial_pool_size = 32;
        ((AVD3D11VAFramesContext*)frames_ctx->hwctx)->BindFlags = bind_flags;
        ret = av_hwframe_ctx_init(frames_ref_);
        if(ret < 0) {
            GSR_ERROR("encoder: av_hwframe_ctx_init failed: %s", av_err(ret).c_str());
            return false;
        }
    }

    frame_ = av_frame_alloc();
    if(!frame_)
        return false;

    if(open_codec(config.codec, config, width, height))
        return true;
    if(config.codec != VideoCodec::H264) {
        GSR_WARN("encoder: %s is not available on this GPU, falling back to h264", encoder_name(config.codec, vendor_));
        if(open_codec(VideoCodec::H264, config, width, height))
            return true;
    }
    return false;
}

void VideoEncoder::free_codec() {
    avcodec_free_context(&codec_context_);
}

// Upstream create_video_codec_context + open_video_hardware.
bool VideoEncoder::open_codec(VideoCodec codec, const Config &config, int width, int height) {
    free_codec();

    const char *name = encoder_name(codec, vendor_);
    const AVCodec *av_codec = avcodec_find_encoder_by_name(name);
    if(!av_codec) {
        GSR_ERROR("encoder: FFmpeg has no %s encoder", name);
        return false;
    }
    const bool amd = vendor_ == GpuVendor::AMD;

    AVCodecContext *c = avcodec_alloc_context3(av_codec);
    c->width = width;
    c->height = height;
    // Constant frame rate: time base = 1/fps, one tick per frame.
    c->time_base = { 1, config.fps };
    c->framerate = { config.fps, 1 };
    c->sample_aspect_ratio = { 0, 1 };
    c->gop_size = (int)(config.fps * config.keyint);
    // B-frames only on NVIDIA with tune=quality (upstream); AMD's encoders vary
    // too much between generations (HEVC/AV1 often have none).
    c->max_b_frames = config.tune == Tune::Quality && !amd ? 2 : 0;
    c->pix_fmt = AV_PIX_FMT_D3D11;
    c->hw_frames_ctx = av_buffer_ref(frames_ref_);
    c->color_range = AVCOL_RANGE_MPEG;
    c->color_primaries = AVCOL_PRI_BT709;
    c->color_trc = AVCOL_TRC_BT709;
    c->colorspace = AVCOL_SPC_BT709;
    c->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    AVDictionary *options = nullptr;
    const int qp = quality_to_codec_qp(codec, config.quality);
    if(amd) {
        set_amf_options(c, &options, codec, config, qp);
    } else switch(config.bitrate_mode) {
        case BitrateMode::CBR:
            c->bit_rate = (int64_t)config.bitrate_kbps * 1000;
            c->rc_max_rate = c->bit_rate;
            c->rc_buffer_size = (int)c->bit_rate;
            av_dict_set(&options, "rc", "cbr", 0);
            break;
        case BitrateMode::VBR:
            // NVENC's own constant-quality target (upstream used qmin/qmax).
            c->bit_rate = 0;
            av_dict_set(&options, "rc", "vbr", 0);
            av_dict_set_int(&options, "cq", quality_to_h264_qp(config.quality), 0);
            break;
        case BitrateMode::QP:
            av_dict_set(&options, "rc", "constqp", 0);
            av_dict_set_int(&options, "qp", qp, 0);
            break;
    }

    switch(codec) {
        case VideoCodec::H264:
            av_dict_set(&options, "profile", "high", 0);
            av_dict_set(&options, "coder", "cabac", 0);
            break;
        case VideoCodec::HEVC:
            av_dict_set(&options, "profile", "main", 0);
            break;
        case VideoCodec::AV1:
            break;
    }

    if(!amd) {
        av_dict_set(&options, "tune", "ll", 0);
        av_dict_set_int(&options, "forced-idr", 1, 0);
        av_dict_set_int(&options, "b_ref_mode", 0, 0);
        if(config.tune == Tune::Quality) {
            av_dict_set(&options, "multipass", "fullres", 0);
            av_dict_set(&options, "preset", "p6", 0);
            av_dict_set_int(&options, "rc-lookahead", 0, 0);
        }
    }
    av_dict_set(&options, "strict", "experimental", 0);

    const int ret = avcodec_open2(c, av_codec, &options);
    av_dict_free(&options);
    if(ret < 0) {
        GSR_ERROR("encoder: could not open %s: %s", name, av_err(ret).c_str());
        avcodec_free_context(&c);
        return false;
    }

    codec_context_ = c;
    codec_ = codec;
    const char *mode = config.bitrate_mode == BitrateMode::CBR ? "cbr" : config.bitrate_mode == BitrateMode::VBR && !amd ? "vbr" : "qp";
    GSR_INFO("encoder: %s %dx%d @ %d fps, %s%s, keyframe every %.1f s", name, width, height, config.fps, mode,
             config.bitrate_mode == BitrateMode::CBR ? (" " + std::to_string(config.bitrate_kbps) + " kbps").c_str() : "",
             config.keyint);
    return true;
}

bool VideoEncoder::new_frame(ID3D11Texture2D **texture, UINT *slice) {
    av_frame_unref(frame_);
    const int ret = av_hwframe_get_buffer(frames_ref_, frame_, 0);
    if(ret < 0) {
        GSR_ERROR("encoder: av_hwframe_get_buffer failed: %s", av_err(ret).c_str());
        have_frame_ = false;
        return false;
    }
    frame_->color_range = codec_context_->color_range;
    frame_->color_primaries = codec_context_->color_primaries;
    frame_->color_trc = codec_context_->color_trc;
    frame_->colorspace = codec_context_->colorspace;
    *texture = (ID3D11Texture2D*)frame_->data[0];
    *slice = (UINT)(intptr_t)frame_->data[1];
    have_frame_ = true;
    return true;
}

bool VideoEncoder::send(int64_t pts, bool force_keyframe) {
    if(!have_frame_)
        return false;
    frame_->pts = pts;
    frame_->pict_type = force_keyframe ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
    // send_frame takes its own reference, so the same texture can be sent again
    // with the next pts when the screen did not change (duplicate frame).
    const int ret = avcodec_send_frame(codec_context_, frame_);
    frame_->pict_type = AV_PICTURE_TYPE_NONE;
    if(ret < 0) {
        GSR_ERROR("encoder: avcodec_send_frame failed: %s", av_err(ret).c_str());
        return false;
    }
    return true;
}

void VideoEncoder::send_flush() {
    if(codec_context_)
        avcodec_send_frame(codec_context_, nullptr);
}

bool VideoEncoder::receive(AVPacket *packet) {
    return avcodec_receive_packet(codec_context_, packet) == 0;
}

} // namespace gsr
