// Monitor capture with DXGI Desktop Duplication.
// Replaces upstream's KMS / X11 / portal capture backends.
#pragma once

#include "util.h"

#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <vector>
#include <string>

namespace gsr {

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------
// Monitors
// ---------------------------------------------------------------------------

struct MonitorInfo {
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    HMONITOR monitor = nullptr;
    std::wstring device_name;  // \\.\DISPLAY1
    std::wstring adapter_name; // NVIDIA GeForce RTX 3070
    RECT rect = {};            // desktop coordinates
    bool primary = false;
};

// Every monitor attached to the desktop, on every GPU.
std::vector<MonitorInfo> enumerate_monitors();

// Resolves the [capture] monitor setting: "focused", "primary", "2", "\\.\DISPLAY2".
// Falls back to the primary monitor (logged) when the setting matches nothing.
bool find_monitor(const std::string &setting, MonitorInfo &out);

// The monitor under the foreground window.
HMONITOR foreground_monitor();

// ---------------------------------------------------------------------------
// DesktopCapture
// ---------------------------------------------------------------------------

class DesktopCapture {
public:
    DesktopCapture() = default;
    ~DesktopCapture();
    DesktopCapture(const DesktopCapture&) = delete;
    DesktopCapture &operator=(const DesktopCapture&) = delete;

    // |device| must have been created on |monitor.adapter|.
    bool init(ID3D11Device *device, const MonitorInfo &monitor, bool draw_cursor);

    // Picks up whatever changed on screen since the last call. Never blocks.
    // Handles lost duplication (resolution change, UAC prompt, fullscreen
    // switch) by recreating it; until then the last image stays.
    void poll();

    // The current image with the cursor drawn on it, or nullptr before the
    // first frame arrived. Valid until the next poll()/frame() call.
    ID3D11Texture2D *frame();

    // Switches to another monitor on the same GPU. Returns false (and keeps the
    // current monitor) if it is driven by a different GPU.
    bool switch_monitor(const MonitorInfo &monitor);

    HMONITOR monitor() const { return monitor_.monitor; }
    const MonitorInfo &monitor_info() const { return monitor_; }
    // Size of the captured image (unrotated, as Desktop Duplication delivers it).
    int width() const { return width_; }
    int height() const { return height_; }
    DXGI_MODE_ROTATION rotation() const { return rotation_; }
    // Increments every time the image or cursor changed.
    uint64_t frame_counter() const { return frame_counter_; }

private:
    bool create_duplication();
    void release_duplication();
    bool ensure_textures(const D3D11_TEXTURE2D_DESC &src_desc);
    bool init_cursor_pipeline();
    void update_cursor_shape(const std::vector<uint8_t> &buffer, const DXGI_OUTDUPL_POINTER_SHAPE_INFO &info);
    void draw_cursor();

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    MonitorInfo monitor_;
    ComPtr<IDXGIOutputDuplication> duplication_;
    double next_retry_time_ = 0.0;
    bool lost_logged_ = false;

    int width_ = 0, height_ = 0;
    DXGI_MODE_ROTATION rotation_ = DXGI_MODE_ROTATION_IDENTITY;
    ComPtr<ID3D11Texture2D> desktop_;   // last desktop image, no cursor
    ComPtr<ID3D11Texture2D> composed_;  // desktop + cursor
    ComPtr<ID3D11RenderTargetView> composed_rtv_;
    bool have_frame_ = false;
    bool composed_dirty_ = true;
    uint64_t frame_counter_ = 0;

    // Cursor
    bool draw_cursor_ = true;
    bool cursor_visible_ = false;
    POINT cursor_pos_ = {};
    int cursor_w_ = 0, cursor_h_ = 0;
    bool cursor_has_invert_ = false;
    ComPtr<ID3D11ShaderResourceView> cursor_color_srv_;  // premultiplied alpha
    ComPtr<ID3D11ShaderResourceView> cursor_invert_srv_; // white = invert screen (XOR)
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11Buffer> rect_cb_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11BlendState> blend_alpha_;
    ComPtr<ID3D11BlendState> blend_invert_;
    std::vector<uint8_t> shape_buffer_;
};

} // namespace gsr
