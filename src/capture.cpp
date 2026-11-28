#include "capture.h"

#include <d3dcompiler.h>
#include <algorithm>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace gsr {

// ---------------------------------------------------------------------------
// Monitors
// ---------------------------------------------------------------------------

std::vector<MonitorInfo> enumerate_monitors() {
    std::vector<MonitorInfo> result;
    ComPtr<IDXGIFactory1> factory;
    if(FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return result;

    ComPtr<IDXGIAdapter1> adapter;
    for(UINT a = 0; factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
        DXGI_ADAPTER_DESC1 adesc = {};
        adapter->GetDesc1(&adesc);
        ComPtr<IDXGIOutput> output;
        for(UINT o = 0; adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
            DXGI_OUTPUT_DESC odesc = {};
            output->GetDesc(&odesc);
            if(!odesc.AttachedToDesktop)
                continue;

            MonitorInfo info;
            info.adapter = adapter;
            info.output = output;
            info.monitor = odesc.Monitor;
            info.device_name = odesc.DeviceName;
            info.adapter_name = adesc.Description;
            info.rect = odesc.DesktopCoordinates;

            MONITORINFO mi = { sizeof(mi) };
            if(GetMonitorInfoW(odesc.Monitor, &mi))
                info.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            result.push_back(info);
        }
    }
    return result;
}

HMONITOR foreground_monitor() {
    HWND hwnd = GetForegroundWindow();
    if(!hwnd)
        return MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    return MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
}

bool find_monitor(const std::string &setting, MonitorInfo &out) {
    const std::vector<MonitorInfo> monitors = enumerate_monitors();
    if(monitors.empty()) {
        GSR_ERROR("no monitors found");
        return false;
    }

    std::string s = setting;
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });

    auto pick = [&](auto pred) -> bool {
        for(const MonitorInfo &m : monitors) {
            if(pred(m)) { out = m; return true; }
        }
        return false;
    };

    bool found = false;
    if(s == "focused" || s.empty()) {
        const HMONITOR fg = foreground_monitor();
        found = pick([&](const MonitorInfo &m) { return m.monitor == fg; });
    } else if(s == "primary") {
        found = pick([](const MonitorInfo &m) { return m.primary; });
    } else if(!s.empty() && std::all_of(s.begin(), s.end(), ::isdigit)) {
        // "2" -> \\.\DISPLAY2 (the number Windows shows), else the 2nd monitor found.
        const std::wstring wanted = L"\\\\.\\DISPLAY" + to_wide(s);
        found = pick([&](const MonitorInfo &m) { return _wcsicmp(m.device_name.c_str(), wanted.c_str()) == 0; });
        const size_t index = (size_t)atoi(s.c_str());
        if(!found && index >= 1 && index <= monitors.size()) {
            out = monitors[index - 1];
            found = true;
        }
    } else {
        const std::wstring wanted = to_wide(setting);
        found = pick([&](const MonitorInfo &m) { return _wcsicmp(m.device_name.c_str(), wanted.c_str()) == 0; });
    }

    if(!found) {
        GSR_WARN("monitor '%s' not found, using the primary monitor", setting.c_str());
        found = pick([](const MonitorInfo &m) { return m.primary; });
        if(!found)
            out = monitors[0];
    }
    return true;
}

// ---------------------------------------------------------------------------
// Cursor shader: one textured quad, positioned by a constant buffer
// ---------------------------------------------------------------------------

static const char *kCursorShader = R"(
cbuffer Rect : register(b0) { float4 rect; }; // left, top, right, bottom in clip space
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VSOut vs_main(uint id : SV_VertexID) {
    float2 uv = float2(id & 1, id >> 1);
    VSOut o;
    o.uv = uv;
    o.pos = float4(lerp(rect.x, rect.z, uv.x), lerp(rect.y, rect.w, uv.y), 0.0, 1.0);
    return o;
}
Texture2D tex : register(t0);
SamplerState samp : register(s0);
float4 ps_main(VSOut i) : SV_Target { return tex.Sample(samp, i.uv); }
)";

DesktopCapture::~DesktopCapture() {
    release_duplication();
}

bool DesktopCapture::init(ID3D11Device *device, const MonitorInfo &monitor, bool draw_cursor) {
    device_ = device;
    device_->GetImmediateContext(&context_);
    monitor_ = monitor;
    draw_cursor_ = draw_cursor;

    if(draw_cursor_ && !init_cursor_pipeline()) {
        GSR_WARN("capture: cursor drawing unavailable, recording without the cursor");
        draw_cursor_ = false;
    }

    if(!create_duplication())
        return false;
    GSR_INFO("capture: %s on %s, %dx%d", to_utf8(monitor_.device_name).c_str(), to_utf8(monitor_.adapter_name).c_str(), width_, height_);
    return true;
}

bool DesktopCapture::create_duplication() {
    release_duplication();

    // Re-find the output: after a display change the old IDXGIOutput can be stale.
    ComPtr<IDXGIOutput> output;
    for(UINT o = 0; monitor_.adapter->EnumOutputs(o, &output) != DXGI_ERROR_NOT_FOUND; ++o) {
        DXGI_OUTPUT_DESC desc = {};
        output->GetDesc(&desc);
        if(_wcsicmp(desc.DeviceName, monitor_.device_name.c_str()) == 0) {
            monitor_.output = output;
            monitor_.monitor = desc.Monitor;
            monitor_.rect = desc.DesktopCoordinates;
            break;
        }
    }

    HRESULT hr = E_FAIL;
    ComPtr<IDXGIOutput5> output5;
    if(SUCCEEDED(monitor_.output.As(&output5))) {
        // Asking for 8-bit BGRA only: on an HDR desktop Windows converts to SDR for us.
        const DXGI_FORMAT formats[] = { DXGI_FORMAT_B8G8R8A8_UNORM };
        hr = output5->DuplicateOutput1(device_.Get(), 0, 1, formats, &duplication_);
    }
    if(FAILED(hr)) {
        ComPtr<IDXGIOutput1> output1;
        if(SUCCEEDED(monitor_.output.As(&output1)))
            hr = output1->DuplicateOutput(device_.Get(), &duplication_);
    }

    if(FAILED(hr)) {
        // E_ACCESSDENIED: secure desktop (UAC / lock screen). Keep retrying quietly.
        if(!lost_logged_)
            GSR_WARN("capture: desktop duplication unavailable for %s (%s), retrying", to_utf8(monitor_.device_name).c_str(), hr_str(hr).c_str());
        lost_logged_ = true;
        duplication_.Reset();
        next_retry_time_ = clock_seconds() + 0.25;
        return false;
    }

    DXGI_OUTDUPL_DESC desc = {};
    duplication_->GetDesc(&desc);
    rotation_ = desc.Rotation;
    if(width_ == 0) {
        width_ = (int)desc.ModeDesc.Width;
        height_ = (int)desc.ModeDesc.Height;
    }
    if(lost_logged_)
        GSR_INFO("capture: desktop duplication restored");
    lost_logged_ = false;
    return true;
}

void DesktopCapture::release_duplication() {
    duplication_.Reset();
}

bool DesktopCapture::ensure_textures(const D3D11_TEXTURE2D_DESC &src_desc) {
    if(desktop_) {
        D3D11_TEXTURE2D_DESC cur = {};
        desktop_->GetDesc(&cur);
        if(cur.Width == src_desc.Width && cur.Height == src_desc.Height && cur.Format == src_desc.Format)
            return true;
    }

    desktop_.Reset();
    composed_.Reset();
    composed_rtv_.Reset();

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = src_desc.Width;
    desc.Height = src_desc.Height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = src_desc.Format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    if(FAILED(device_->CreateTexture2D(&desc, nullptr, &desktop_)) || FAILED(device_->CreateTexture2D(&desc, nullptr, &composed_))) {
        GSR_ERROR("capture: failed to create %ux%u frame textures", desc.Width, desc.Height);
        return false;
    }
    device_->CreateRenderTargetView(composed_.Get(), nullptr, &composed_rtv_);

    if(width_ != 0 && (width_ != (int)desc.Width || height_ != (int)desc.Height))
        GSR_INFO("capture: monitor size changed to %ux%u", desc.Width, desc.Height);
    width_ = (int)desc.Width;
    height_ = (int)desc.Height;
    return true;
}

void DesktopCapture::poll() {
    if(!duplication_) {
        if(clock_seconds() < next_retry_time_ || !create_duplication())
            return;
    }

    DXGI_OUTDUPL_FRAME_INFO info = {};
    ComPtr<IDXGIResource> resource;
    HRESULT hr = duplication_->AcquireNextFrame(0, &info, &resource);
    if(hr == DXGI_ERROR_WAIT_TIMEOUT)
        return;
    if(FAILED(hr)) {
        // DXGI_ERROR_ACCESS_LOST: mode change, fullscreen switch, UAC. Recreate.
        GSR_INFO("capture: duplication lost (%s), recreating", hr_str(hr).c_str());
        release_duplication();
        next_retry_time_ = clock_seconds() + 0.05;
        return;
    }

    if(info.LastPresentTime.QuadPart != 0 && resource) {
        ComPtr<ID3D11Texture2D> tex;
        if(SUCCEEDED(resource.As(&tex))) {
            D3D11_TEXTURE2D_DESC desc = {};
            tex->GetDesc(&desc);
            if(ensure_textures(desc)) {
                context_->CopyResource(desktop_.Get(), tex.Get());
                have_frame_ = true;
                composed_dirty_ = true;
                ++frame_counter_;
            }
        }
    }

    if(info.LastMouseUpdateTime.QuadPart != 0) {
        const bool visible = info.PointerPosition.Visible != FALSE;
        if(visible != cursor_visible_ || info.PointerPosition.Position.x != cursor_pos_.x || info.PointerPosition.Position.y != cursor_pos_.y) {
            cursor_visible_ = visible;
            cursor_pos_ = info.PointerPosition.Position;
            composed_dirty_ = true;
            ++frame_counter_;
        }
    }

    if(info.PointerShapeBufferSize > 0 && draw_cursor_) {
        shape_buffer_.resize(info.PointerShapeBufferSize);
        UINT required = 0;
        DXGI_OUTDUPL_POINTER_SHAPE_INFO shape = {};
        if(SUCCEEDED(duplication_->GetFramePointerShape((UINT)shape_buffer_.size(), shape_buffer_.data(), &required, &shape))) {
            update_cursor_shape(shape_buffer_, shape);
            composed_dirty_ = true;
            ++frame_counter_;
        }
    }

    duplication_->ReleaseFrame();
}

ID3D11Texture2D *DesktopCapture::frame() {
    if(!have_frame_)
        return nullptr;

    // Cursor rotated with the monitor is not handled yet; skip it there.
    const bool cursor_on = draw_cursor_ && cursor_visible_ && cursor_color_srv_ && rotation_ <= DXGI_MODE_ROTATION_IDENTITY;
    if(!cursor_on)
        return desktop_.Get();

    if(composed_dirty_) {
        context_->CopyResource(composed_.Get(), desktop_.Get());
        draw_cursor();
        composed_dirty_ = false;
    }
    return composed_.Get();
}

bool DesktopCapture::switch_monitor(const MonitorInfo &monitor) {
    DXGI_ADAPTER_DESC1 a = {}, b = {};
    monitor_.adapter->GetDesc1(&a);
    monitor.adapter->GetDesc1(&b);
    if(memcmp(&a.AdapterLuid, &b.AdapterLuid, sizeof(LUID)) != 0)
        return false;

    monitor_ = monitor;
    have_frame_ = false;
    cursor_visible_ = false;
    lost_logged_ = false;
    if(!create_duplication())
        return true; // retried on the next poll()
    GSR_INFO("capture: switched to %s", to_utf8(monitor_.device_name).c_str());
    return true;
}

// ---------------------------------------------------------------------------
// Cursor
// ---------------------------------------------------------------------------

bool DesktopCapture::init_cursor_pipeline() {
    ComPtr<ID3DBlob> vs_blob, ps_blob, errors;
    if(FAILED(D3DCompile(kCursorShader, strlen(kCursorShader), "cursor", nullptr, nullptr, "vs_main", "vs_4_0", 0, 0, &vs_blob, &errors)) ||
       FAILED(D3DCompile(kCursorShader, strlen(kCursorShader), "cursor", nullptr, nullptr, "ps_main", "ps_4_0", 0, 0, &ps_blob, &errors))) {
        GSR_ERROR("capture: cursor shader compile failed: %s", errors ? (const char*)errors->GetBufferPointer() : "?");
        return false;
    }
    if(FAILED(device_->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vs_)) ||
       FAILED(device_->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &ps_)))
        return false;

    D3D11_BUFFER_DESC cb = {};
    cb.ByteWidth = 16;
    cb.Usage = D3D11_USAGE_DEFAULT;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if(FAILED(device_->CreateBuffer(&cb, nullptr, &rect_cb_)))
        return false;

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if(FAILED(device_->CreateSamplerState(&sd, &sampler_)))
        return false;

    // Premultiplied alpha.
    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if(FAILED(device_->CreateBlendState(&bd, &blend_alpha_)))
        return false;

    // XOR cursor parts: out = src*(1-dst) + dst*(1-src). White src inverts, black leaves it.
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_INV_DEST_COLOR;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_COLOR;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    if(FAILED(device_->CreateBlendState(&bd, &blend_invert_)))
        return false;
    return true;
}

static ComPtr<ID3D11ShaderResourceView> make_cursor_texture(ID3D11Device *device, int w, int h, const std::vector<uint32_t> &pixels) {
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data = { pixels.data(), (UINT)(w * 4), 0 };
    ComPtr<ID3D11Texture2D> tex;
    ComPtr<ID3D11ShaderResourceView> srv;
    if(SUCCEEDED(device->CreateTexture2D(&desc, &data, &tex)))
        device->CreateShaderResourceView(tex.Get(), nullptr, &srv);
    return srv;
}

void DesktopCapture::update_cursor_shape(const std::vector<uint8_t> &buf, const DXGI_OUTDUPL_POINTER_SHAPE_INFO &info) {
    const bool mono = info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
    const int w = (int)info.Width;
    const int h = mono ? (int)info.Height / 2 : (int)info.Height;
    if(w <= 0 || h <= 0)
        return;

    std::vector<uint32_t> color(w * h, 0), invert(w * h, 0);
    bool any_invert = false;

    for(int y = 0; y < h; ++y) {
        for(int x = 0; x < w; ++x) {
            uint32_t c = 0, inv = 0;
            if(mono) {
                const uint8_t and_byte = buf[y * info.Pitch + x / 8];
                const uint8_t xor_byte = buf[(y + h) * info.Pitch + x / 8];
                const uint8_t bit = 0x80 >> (x % 8);
                const bool and_bit = (and_byte & bit) != 0;
                const bool xor_bit = (xor_byte & bit) != 0;
                if(!and_bit)      c = xor_bit ? 0xFFFFFFFF : 0xFF000000; // opaque white / black
                else if(xor_bit)  inv = 0xFFFFFFFF;                      // invert screen
            } else {
                const uint32_t px = *(const uint32_t*)&buf[y * info.Pitch + x * 4];
                const uint32_t a = px >> 24;
                if(info.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR) {
                    // Straight alpha -> premultiplied.
                    const uint32_t r = ((px >> 16) & 0xFF) * a / 255, g = ((px >> 8) & 0xFF) * a / 255, b = (px & 0xFF) * a / 255;
                    c = (a << 24) | (r << 16) | (g << 8) | b;
                } else { // masked colour: alpha byte is a mask, 0 = draw, 0xFF = XOR with screen
                    if(a == 0)                   c = 0xFF000000 | (px & 0xFFFFFF);
                    else if((px & 0xFFFFFF) != 0) inv = 0xFFFFFFFF;
                }
            }
            color[y * w + x] = c;
            invert[y * w + x] = inv;
            any_invert |= inv != 0;
        }
    }

    cursor_w_ = w;
    cursor_h_ = h;
    cursor_color_srv_ = make_cursor_texture(device_.Get(), w, h, color);
    cursor_has_invert_ = any_invert;
    cursor_invert_srv_ = any_invert ? make_cursor_texture(device_.Get(), w, h, invert) : nullptr;
}

void DesktopCapture::draw_cursor() {
    if(width_ <= 0 || height_ <= 0)
        return;

    const float rect[4] = {
        (float)cursor_pos_.x / width_ * 2.0f - 1.0f,
        1.0f - (float)cursor_pos_.y / height_ * 2.0f,
        (float)(cursor_pos_.x + cursor_w_) / width_ * 2.0f - 1.0f,
        1.0f - (float)(cursor_pos_.y + cursor_h_) / height_ * 2.0f,
    };
    context_->UpdateSubresource(rect_cb_.Get(), 0, nullptr, rect, 0, 0);

    D3D11_VIEWPORT vp = { 0.0f, 0.0f, (float)width_, (float)height_, 0.0f, 1.0f };
    ID3D11RenderTargetView *rtv = composed_rtv_.Get();
    context_->OMSetRenderTargets(1, &rtv, nullptr);
    context_->RSSetViewports(1, &vp);
    context_->RSSetState(nullptr);
    context_->IASetInputLayout(nullptr);
    context_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    context_->VSSetShader(vs_.Get(), nullptr, 0);
    context_->VSSetConstantBuffers(0, 1, rect_cb_.GetAddressOf());
    context_->PSSetShader(ps_.Get(), nullptr, 0);
    context_->PSSetSamplers(0, 1, sampler_.GetAddressOf());

    const float blend_factor[4] = {};
    ID3D11ShaderResourceView *srv = cursor_color_srv_.Get();
    context_->PSSetShaderResources(0, 1, &srv);
    context_->OMSetBlendState(blend_alpha_.Get(), blend_factor, 0xFFFFFFFF);
    context_->Draw(4, 0);

    if(cursor_has_invert_ && cursor_invert_srv_) {
        srv = cursor_invert_srv_.Get();
        context_->PSSetShaderResources(0, 1, &srv);
        context_->OMSetBlendState(blend_invert_.Get(), blend_factor, 0xFFFFFFFF);
        context_->Draw(4, 0);
    }

    ID3D11ShaderResourceView *null_srv = nullptr;
    context_->PSSetShaderResources(0, 1, &null_srv);
    context_->OMSetRenderTargets(0, nullptr, nullptr);
}

} // namespace gsr
