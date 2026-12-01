#include "overlay.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace gsr {

static const wchar_t *kOverlayClass = L"GsrStatusOverlay";
static constexpr int kSizeDip = 24; // icon size at 100% display scaling

// Same colours and proportions as the app icon (tools/make_icon.py).
static constexpr float kRing[3] = { 235, 235, 235 };
static constexpr float kGreen[3] = { 118, 185, 0 };

StatusOverlay::~StatusOverlay() {
    destroy();
}

void StatusOverlay::destroy() {
    if(hwnd_)
        DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    visible_ = false;
    drawn_size_ = 0;
}

// Anti-aliased coverage of a disc of radius |r| at distance |d| from its centre.
static float disc(float r, float d) {
    return std::clamp(r - d + 0.5f, 0.0f, 1.0f);
}

// Draws the icon into a premultiplied BGRA bitmap and hands it to the window.
void StatusOverlay::redraw(int size, OverlayState state) {
    // A soft dark edge (halo) keeps the light ring visible on white screens.
    const float c = size / 2.0f;
    const float px = size / (float)kSizeDip;       // one DIP in pixels
    const float halo = 1.6f * px;
    const float outer = c - halo - 0.5f;           // ring, as in the icon: 0.46 / 0.36 / 0.27
    const float inner = outer * (0.36f / 0.46f);
    const float dot = outer * (0.27f / 0.46f);
    const bool with_dot = state == OverlayState::Recording;

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = size;
    bi.bmiHeader.biHeight = -size; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = nullptr;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if(!bitmap) {
        DeleteDC(mem);
        ReleaseDC(nullptr, screen);
        return;
    }
    uint8_t *out = (uint8_t*)bits;
    for(int y = 0; y < size; ++y) {
        for(int x = 0; x < size; ++x) {
            const float d = std::hypot(x + 0.5f - c, y + 0.5f - c);
            // Layers, back to front: halo (black), ring, dot. "Over" blending in
            // premultiplied colour.
            float a = 0, r = 0, g = 0, b = 0;
            auto over = [&](const float *rgb, float alpha) {
                r = rgb[0] * alpha + r * (1 - alpha);
                g = rgb[1] * alpha + g * (1 - alpha);
                b = rgb[2] * alpha + b * (1 - alpha);
                a = alpha + a * (1 - alpha);
            };
            static const float black[3] = { 0, 0, 0 };
            float halo_cov = disc(outer + halo, d) - disc(inner - halo, d);
            if(with_dot)
                halo_cov = std::max(halo_cov, disc(dot + halo, d));
            over(black, 0.45f * std::max(halo_cov, 0.0f));
            over(kRing, disc(outer, d) - disc(inner, d));
            if(with_dot)
                over(kGreen, disc(dot, d));
            uint8_t *p = out + ((size_t)y * size + x) * 4;
            p[0] = (uint8_t)std::lround(b);
            p[1] = (uint8_t)std::lround(g);
            p[2] = (uint8_t)std::lround(r);
            p[3] = (uint8_t)std::lround(a * 255);
        }
    }

    HGDIOBJ old = SelectObject(mem, bitmap);
    POINT src = { 0, 0 };
    SIZE sz = { size, size };
    BLENDFUNCTION blend = { AC_SRC_OVER, 0, 230 /* slightly see-through */, AC_SRC_ALPHA };
    UpdateLayeredWindow(hwnd_, screen, nullptr, &sz, mem, &src, 0, &blend, ULW_ALPHA);
    SelectObject(mem, old);
    DeleteObject(bitmap);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    drawn_size_ = size;
    drawn_state_ = state;
}

void StatusOverlay::update(HINSTANCE instance, OverlayState state, HMONITOR monitor, const Config &config) {
    if(state == OverlayState::Hidden || !config.overlay_enabled || !monitor) {
        if(hwnd_ && visible_) {
            ShowWindow(hwnd_, SW_HIDE);
            visible_ = false;
        }
        return;
    }

    if(!hwnd_) {
        static bool registered = false;
        if(!registered) {
            WNDCLASSEXW wc = { sizeof(wc) };
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = instance;
            wc.lpszClassName = kOverlayClass;
            RegisterClassExW(&wc);
            registered = true;
        }
        hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                kOverlayClass, L"GPU Screen Recorder status", WS_POPUP, 0, 0, 1, 1,
                                nullptr, nullptr, instance, nullptr);
        if(!hwnd_) {
            GSR_ERROR("overlay: CreateWindowEx failed (%lu)", GetLastError());
            return;
        }
        // Keep it out of Desktop Duplication (our own capture) and every other capture.
        // GSR_TEST_OVERLAY_CAPTURABLE=1 leaves it capturable, to check the drawing.
        if(!GetEnvironmentVariableW(L"GSR_TEST_OVERLAY_CAPTURABLE", nullptr, 0) &&
           !SetWindowDisplayAffinity(hwnd_, WDA_EXCLUDEFROMCAPTURE))
            GSR_WARN("overlay: couldn't exclude the indicator from capture (%lu); it may show in videos", GetLastError());
        drawn_size_ = 0;
        placed_ = {};
    }

    // Size and place it in the chosen corner of the recorded monitor.
    MONITORINFO mi = { sizeof(mi) };
    if(!GetMonitorInfoW(monitor, &mi))
        return;
    UINT dpi_x = 96, dpi_y = 96;
    using GetDpiForMonitorFn = HRESULT(WINAPI *)(HMONITOR, int, UINT *, UINT *);
    static const auto get_dpi = (GetDpiForMonitorFn)GetProcAddress(LoadLibraryW(L"shcore.dll"), "GetDpiForMonitor");
    if(get_dpi)
        get_dpi(monitor, 0 /* MDT_EFFECTIVE_DPI */, &dpi_x, &dpi_y);
    const int size = MulDiv(kSizeDip, dpi_x, 96);
    const int ox = MulDiv(config.overlay_offset_x, dpi_x, 96), oy = MulDiv(config.overlay_offset_y, dpi_x, 96);
    const RECT &m = mi.rcMonitor;
    const bool right = config.overlay_corner == OverlayCorner::TopRight || config.overlay_corner == OverlayCorner::BottomRight;
    const bool bottom = config.overlay_corner == OverlayCorner::BottomLeft || config.overlay_corner == OverlayCorner::BottomRight;
    const int x = right ? m.right - ox - size : m.left + ox;
    const int y = bottom ? m.bottom - oy - size : m.top + oy;
    const RECT place = { x, y, x + size, y + size };

    if(size != drawn_size_ || state != drawn_state_)
        redraw(size, state);
    // Reasserting HWND_TOPMOST keeps it above games and other topmost windows.
    const bool moved = !EqualRect(&place, &placed_);
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, size, size,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER | (moved ? 0 : SWP_NOMOVE | SWP_NOSIZE) | (visible_ ? 0 : SWP_SHOWWINDOW));
    placed_ = place;
    visible_ = true;
}

} // namespace gsr
