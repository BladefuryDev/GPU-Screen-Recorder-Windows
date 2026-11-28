#include "color_convert.h"

#include <algorithm>

namespace gsr {

bool ColorConverter::init(ID3D11Device *device, int out_width, int out_height) {
    device_ = device;
    out_w_ = out_width;
    out_h_ = out_height;

    if(FAILED(device_.As(&video_device_))) {
        GSR_ERROR("color conversion: the D3D11 device has no video support");
        return false;
    }
    ComPtr<ID3D11DeviceContext> context;
    device_->GetImmediateContext(&context);
    if(FAILED(context.As(&video_context_))) {
        GSR_ERROR("color conversion: no D3D11 video context");
        return false;
    }
    video_context_.As(&video_context1_); // optional, Windows 10+
    return true;
}

bool ColorConverter::ensure_processor(int in_w, int in_h) {
    if(processor_ && in_w == in_w_ && in_h == in_h_)
        return true;

    processor_.Reset();
    enumerator_.Reset();
    inputs_.clear();

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc = {};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputWidth = in_w;
    desc.InputHeight = in_h;
    desc.OutputWidth = out_w_;
    desc.OutputHeight = out_h_;
    desc.InputFrameRate = { 60, 1 };
    desc.OutputFrameRate = { 60, 1 };
    desc.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;

    HRESULT hr = video_device_->CreateVideoProcessorEnumerator(&desc, &enumerator_);
    if(SUCCEEDED(hr))
        hr = video_device_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_);
    if(FAILED(hr)) {
        GSR_ERROR("color conversion: failed to create video processor for %dx%d -> %dx%d (%s)", in_w, in_h, out_w_, out_h_, hr_str(hr).c_str());
        return false;
    }

    in_w_ = in_w;
    in_h_ = in_h;

    ID3D11VideoProcessor *vp = processor_.Get();
    // No driver "enhancements" (noise reduction, edge enhancement, ...): we want the pixels as they are.
    video_context_->VideoProcessorSetStreamAutoProcessingMode(vp, 0, FALSE);
    video_context_->VideoProcessorSetStreamFrameFormat(vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);

    if(video_context1_) {
        video_context1_->VideoProcessorSetStreamColorSpace1(vp, 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        video_context1_->VideoProcessorSetOutputColorSpace1(vp, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    } else {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE in_cs = {};
        in_cs.RGB_Range = 0; // full 0-255
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE out_cs = {};
        out_cs.YCbCr_Matrix = 1;  // BT.709
        out_cs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        video_context_->VideoProcessorSetStreamColorSpace(vp, 0, &in_cs);
        video_context_->VideoProcessorSetOutputColorSpace(vp, &out_cs);
    }

    // Black bars, given in YCbCr: Y=16/255, Cb=Cr=128/255.
    D3D11_VIDEO_COLOR black = {};
    black.YCbCr = { 16.0f / 255.0f, 0.5f, 0.5f, 1.0f };
    video_context_->VideoProcessorSetOutputBackgroundColor(vp, TRUE, &black);

    if(in_w != out_w_ || in_h != out_h_)
        GSR_INFO("color conversion: scaling %dx%d to %dx%d", in_w, in_h, out_w_, out_h_);
    return true;
}

ID3D11VideoProcessorInputView *ColorConverter::input_view(ID3D11Texture2D *src) {
    for(const InputEntry &e : inputs_)
        if(e.tex.Get() == src)
            return e.view.Get();

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC desc = {};
    desc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    InputEntry entry;
    entry.tex = src;
    const HRESULT hr = video_device_->CreateVideoProcessorInputView(src, enumerator_.Get(), &desc, &entry.view);
    if(FAILED(hr)) {
        GSR_ERROR("color conversion: CreateVideoProcessorInputView failed (%s)", hr_str(hr).c_str());
        return nullptr;
    }
    // Capture swaps between two textures (with / without cursor); keep it small.
    if(inputs_.size() >= 4)
        inputs_.erase(inputs_.begin());
    inputs_.push_back(entry);
    return inputs_.back().view.Get();
}

ID3D11VideoProcessorOutputView *ColorConverter::output_view(ID3D11Texture2D *dst, UINT slice) {
    for(const OutputEntry &e : outputs_)
        if(e.tex.Get() == dst && e.slice == slice)
            return e.view.Get();

    D3D11_TEXTURE2D_DESC tdesc = {};
    dst->GetDesc(&tdesc);

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC desc = {};
    if(tdesc.ArraySize > 1) {
        desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipSlice = 0;
        desc.Texture2DArray.FirstArraySlice = slice;
        desc.Texture2DArray.ArraySize = 1;
    } else {
        desc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    }
    OutputEntry entry;
    entry.tex = dst;
    entry.slice = slice;
    const HRESULT hr = video_device_->CreateVideoProcessorOutputView(dst, enumerator_.Get(), &desc, &entry.view);
    if(FAILED(hr)) {
        GSR_ERROR("color conversion: CreateVideoProcessorOutputView failed (%s)", hr_str(hr).c_str());
        return nullptr;
    }
    // The encoder's frame pool reuses a small set of textures; this list stays short.
    if(outputs_.size() >= 64)
        outputs_.erase(outputs_.begin());
    outputs_.push_back(entry);
    return outputs_.back().view.Get();
}

static D3D11_VIDEO_PROCESSOR_ROTATION to_vp_rotation(DXGI_MODE_ROTATION r) {
    switch(r) {
        case DXGI_MODE_ROTATION_ROTATE90:  return D3D11_VIDEO_PROCESSOR_ROTATION_90;
        case DXGI_MODE_ROTATION_ROTATE180: return D3D11_VIDEO_PROCESSOR_ROTATION_180;
        case DXGI_MODE_ROTATION_ROTATE270: return D3D11_VIDEO_PROCESSOR_ROTATION_270;
        default:                           return D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY;
    }
}

bool ColorConverter::convert(ID3D11Texture2D *src, DXGI_MODE_ROTATION rotation, ID3D11Texture2D *dst, UINT dst_slice) {
    D3D11_TEXTURE2D_DESC sdesc = {};
    src->GetDesc(&sdesc);
    if(!ensure_processor((int)sdesc.Width, (int)sdesc.Height))
        return false;

    ID3D11VideoProcessorInputView *in_view = input_view(src);
    ID3D11VideoProcessorOutputView *out_view = output_view(dst, dst_slice);
    if(!in_view || !out_view)
        return false;

    ID3D11VideoProcessor *vp = processor_.Get();
    const D3D11_VIDEO_PROCESSOR_ROTATION vp_rot = to_vp_rotation(rotation);
    video_context_->VideoProcessorSetStreamRotation(vp, 0, vp_rot != D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY, vp_rot);

    // Size of the picture as it appears on the monitor.
    int disp_w = (int)sdesc.Width, disp_h = (int)sdesc.Height;
    if(vp_rot == D3D11_VIDEO_PROCESSOR_ROTATION_90 || vp_rot == D3D11_VIDEO_PROCESSOR_ROTATION_270)
        std::swap(disp_w, disp_h);

    // Fit inside the output, keep aspect, centre.
    const double scale = std::min((double)out_w_ / disp_w, (double)out_h_ / disp_h);
    int dw = (int)(disp_w * scale + 0.5) & ~1;
    int dh = (int)(disp_h * scale + 0.5) & ~1;
    dw = std::min(dw, out_w_);
    dh = std::min(dh, out_h_);
    const int dx = ((out_w_ - dw) / 2) & ~1;
    const int dy = ((out_h_ - dh) / 2) & ~1;

    const RECT src_rect = { 0, 0, (LONG)sdesc.Width, (LONG)sdesc.Height };
    const RECT dst_rect = { dx, dy, dx + dw, dy + dh };
    const RECT out_rect = { 0, 0, out_w_, out_h_ };
    video_context_->VideoProcessorSetStreamSourceRect(vp, 0, TRUE, &src_rect);
    video_context_->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &dst_rect);
    video_context_->VideoProcessorSetOutputTargetRect(vp, TRUE, &out_rect);

    D3D11_VIDEO_PROCESSOR_STREAM stream = {};
    stream.Enable = TRUE;
    stream.pInputSurface = in_view;
    const HRESULT hr = video_context_->VideoProcessorBlt(vp, out_view, 0, 1, &stream);
    if(FAILED(hr)) {
        GSR_ERROR("color conversion: VideoProcessorBlt failed (%s)", hr_str(hr).c_str());
        return false;
    }
    return true;
}

} // namespace gsr
