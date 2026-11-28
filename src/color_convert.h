// BGRA -> NV12 (BT.709, limited range) on the GPU's video processor.
// Replaces upstream's color_conversion.c GLSL shaders. Also scales and
// letterboxes when the monitor size differs from the video size.
#pragma once

#include "util.h"

#include <d3d11_1.h>
#include <wrl/client.h>
#include <vector>

namespace gsr {

using Microsoft::WRL::ComPtr;

class ColorConverter {
public:
    bool init(ID3D11Device *device, int out_width, int out_height);

    // Draws |src| into array slice |dst_slice| of the NV12 texture |dst|,
    // fitted inside the output size with black bars where aspect ratios differ.
    bool convert(ID3D11Texture2D *src, DXGI_MODE_ROTATION rotation, ID3D11Texture2D *dst, UINT dst_slice);

private:
    bool ensure_processor(int in_w, int in_h);
    ID3D11VideoProcessorInputView *input_view(ID3D11Texture2D *src);
    ID3D11VideoProcessorOutputView *output_view(ID3D11Texture2D *dst, UINT slice);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11VideoDevice> video_device_;
    ComPtr<ID3D11VideoContext> video_context_;
    ComPtr<ID3D11VideoContext1> video_context1_;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    ComPtr<ID3D11VideoProcessor> processor_;
    int out_w_ = 0, out_h_ = 0;
    int in_w_ = 0, in_h_ = 0;

    struct InputEntry { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11VideoProcessorInputView> view; };
    struct OutputEntry { ComPtr<ID3D11Texture2D> tex; UINT slice; ComPtr<ID3D11VideoProcessorOutputView> view; };
    std::vector<InputEntry> inputs_;
    std::vector<OutputEntry> outputs_;
};

} // namespace gsr
