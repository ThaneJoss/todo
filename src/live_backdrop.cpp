#define NOMINMAX
#include "live_backdrop.h"

#include <dwmapi.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <limits>
#include <new>
#include <vector>

namespace glass {
namespace {
bool intersects(const RECT& a, const RECT& b) {
    RECT overlap{};
    return IntersectRect(&overlap, &a, &b) != FALSE;
}

struct Layer {
    HWND hwnd;
    RECT bounds, interior;
    bool behind;

    bool operator==(const Layer& other) const {
        return hwnd == other.hwnd && behind == other.behind && EqualRect(&bounds, &other.bounds) &&
               EqualRect(&interior, &other.interior);
    }
};

struct Scene {
    HWND widget;
    RECT vicinity;
    int margin;
    bool behind = false;
    std::vector<Layer> layers;
};

BOOL CALLBACK inspect(HWND hwnd, LPARAM arg) {
    auto& scene = *reinterpret_cast<Scene*>(arg);
    if (hwnd == scene.widget) {
        scene.behind = true;
        return TRUE;
    }
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
    RECT bounds{};
    if (!GetWindowRect(hwnd, &bounds)) return FALSE;
    if (IsRectEmpty(&bounds)) return TRUE;
    RECT influence = bounds;
    InflateRect(&influence, scene.margin, scene.margin);
    if (!intersects(influence, scene.vicinity)) return TRUE;
    DWORD cloaked{};
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return TRUE;
    RECT interior{};
    if (scene.behind) {
        wchar_t cls[64]{};
        if (!GetClassNameW(hwnd, cls, 64)) return FALSE;
        const bool desktop = !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW");
        const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        DWORD affinity{};
        if (desktop || (!(ex & (WS_EX_LAYERED | WS_EX_TRANSPARENT)) && wcscmp(cls, L"#32768") &&
                        wcscmp(cls, L"SysShadow") && wcscmp(cls, L"tooltips_class32") &&
                        (!GetWindowDisplayAffinity(hwnd, &affinity) || affinity == WDA_NONE))) {
            interior = bounds;
            if (!desktop) {
                // Keep away from rounded corners, frames, custom regions and their shadows.
                HRGN region = CreateRectRgn(0, 0, 0, 0);
                if (!region) return FALSE;
                const int type = GetWindowRgn(hwnd, region);
                if (type == SIMPLEREGION) {
                    GetRgnBox(region, &interior);
                    OffsetRect(&interior, bounds.left, bounds.top);
                } else if (type != ERROR) {
                    SetRectEmpty(&interior);
                }
                DeleteObject(region);
                InflateRect(&interior, -scene.margin / 2, -scene.margin / 2);
            }
        }
    }
    // Limit work if another application has an unusually large window stack.
    if (scene.layers.size() >= 256) return FALSE;
    scene.layers.push_back({hwnd, influence, interior, scene.behind});
    return TRUE;
}

bool noOwnShadow(HWND hwnd) {
    if (GetClassLongPtrW(hwnd, GCL_STYLE) & CS_DROPSHADOW) return false;
    BOOL composition{};
    if (FAILED(DwmIsCompositionEnabled(&composition))) return false;
    if (!composition) return true;
    BOOL enabled{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_NCRENDERING_ENABLED, &enabled, sizeof(enabled)))) {
        // Some compositors implement layered windows but have no native DWM
        // frame. Only accept a bare layered popup with no frame or class shadow.
        const auto style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        const auto ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        return (ex & WS_EX_LAYERED) && (style & WS_POPUP) && !(style & (WS_CAPTION | WS_THICKFRAME)) &&
               !(ex & (WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE | WS_EX_WINDOWEDGE | WS_EX_STATICEDGE));
    }
    if (!enabled) return true;
    const DWMNCRENDERINGPOLICY policy = DWMNCRP_DISABLED;
    return SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_NCRENDERING_POLICY, &policy, sizeof(policy))) &&
           SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_NCRENDERING_ENABLED, &enabled, sizeof(enabled))) &&
           !enabled;
}

struct Strip {
    HDC dc{};
    HBITMAP bitmap{};
    HGDIOBJ previous{};
    DWORD* bits{};
    int width{}, height{};
    RECT bounds{};
    std::vector<DWORD> pixels;
    bool readable{};

    ~Strip() {
        if (dc && previous) SelectObject(dc, previous);
        if (bitmap) DeleteObject(bitmap);
        if (dc) DeleteDC(dc);
    }
    bool prepare(HDC screen, const RECT& r) {
        const int w = r.right - r.left, h = r.bottom - r.top;
        bounds = r;
        if (!w || !h) return true;
        if (bits && width == w && height == h) return true;
        if (!dc && !(dc = CreateCompatibleDC(screen))) return false;
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        void* raw{};
        HBITMAP next = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &raw, nullptr, 0);
        if (!next) return false;
        auto old = SelectObject(dc, next);
        if (!old || old == HGDI_ERROR) {
            DeleteObject(next);
            return false;
        }
        if (bitmap)
            DeleteObject(bitmap);
        else
            previous = old;
        bitmap = next;
        bits = static_cast<DWORD*>(raw);
        width = w;
        height = h;
        pixels.resize(size_t(w) * h);
        return true;
    }
    bool setClip(const std::vector<Layer>& layers) {
        readable = false;
        if (IsRectEmpty(&bounds)) return true;
        // Build a destination clip in screen coordinates, front to back. This
        // prevents even transient reads of overlying popups and unrelated windows.
        struct Region {
            HRGN handle = CreateRectRgn(0, 0, 0, 0);
            ~Region() {
                if (handle) DeleteObject(handle);
            }
        };
        Region free, allowed, rect, part;
        if (!free.handle || !allowed.handle || !rect.handle || !part.handle ||
            !SetRectRgn(free.handle, bounds.left, bounds.top, bounds.right, bounds.bottom))
            return false;
        for (const auto& layer : layers) {
            const RECT& safe = layer.interior;
            if (layer.behind && !IsRectEmpty(&safe)) {
                if (!SetRectRgn(rect.handle, safe.left, safe.top, safe.right, safe.bottom) ||
                    !CombineRgn(part.handle, free.handle, rect.handle, RGN_AND) ||
                    !CombineRgn(allowed.handle, allowed.handle, part.handle, RGN_OR))
                    return false;
            }
            const RECT& area = layer.bounds;
            if (!SetRectRgn(rect.handle, area.left, area.top, area.right, area.bottom)) return false;
            const int type = CombineRgn(free.handle, free.handle, rect.handle, RGN_DIFF);
            if (type == ERROR) return false;
            if (type == NULLREGION) break;
        }
        if (!OffsetRgn(allowed.handle, -bounds.left, -bounds.top)) return false;
        const int selected = SelectClipRgn(dc, allowed.handle);
        if (selected == ERROR) return false;
        readable = selected != NULLREGION;
        std::fill_n(bits, pixels.size(), 0u);
        return true;
    }
    bool capture(HDC screen, bool& changed) {
        if (!readable) return true;
        if (!BitBlt(dc, 0, 0, width, height, screen, bounds.left, bounds.top, SRCCOPY | CAPTUREBLT) ||
            !GdiFlush())
            return false;
        // The reserved X byte in a screen BGRX bitmap is not visible content.
        for (size_t i = 0; i < pixels.size(); ++i) bits[i] &= 0x00ffffffu;
        const size_t bytes = pixels.size() * sizeof(DWORD);
        if (std::memcmp(pixels.data(), bits, bytes)) {
            std::memcpy(pixels.data(), bits, bytes);
            changed = true;
        }
        return true;
    }
    bool color(POINT p, COLORREF& result) const {
        if (!PtInRect(&bounds, p)) return false;
        const DWORD pixel = pixels[size_t(p.y - bounds.top) * width + p.x - bounds.left];
        result = RGB((pixel >> 16) & 255, (pixel >> 8) & 255, pixel & 255);
        return true;
    }
};

struct ScreenDC {
    HDC value = GetDC(nullptr);
    ~ScreenDC() {
        if (value) ReleaseDC(nullptr, value);
    }
};
} // namespace

struct LiveBackdrop::Frame {
    RECT window{};
    int pad{};
    std::vector<Layer> layers;
    std::array<Strip, 4> strips;

    bool refresh(HWND hwnd, const RECT& client, int dpi, bool& changed) {
        RECT box{};
        if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd) || IsRectEmpty(&client) ||
            !GetWindowRect(hwnd, &box) || IsRectEmpty(&box) || box.right - box.left > 8192 ||
            box.bottom - box.top > 8192 || !noOwnShadow(hwnd))
            return false;
        RECT contained{};
        if (!IntersectRect(&contained, &box, &client) || !EqualRect(&contained, &client)) return false;
        MONITORINFO display{sizeof(display), {}, {}, 0};
        if (!GetMonitorInfoW(MonitorFromRect(&box, MONITOR_DEFAULTTONULL), &display) ||
            !IntersectRect(&contained, &box, &display.rcMonitor) || !EqualRect(&contained, &box))
            return false;
        const int depth = std::clamp(MulDiv(24, dpi, 96), 16, 80);
        RECT around = box;
        InflateRect(&around, depth, depth);
        Scene before{hwnd, around, std::clamp(MulDiv(32, dpi, 96), 24, 96), false, {}};
        before.layers.reserve(256);
        if (!EnumWindows(inspect, reinterpret_cast<LPARAM>(&before)) || !before.behind) return false;
        // A fully covered shell cannot be contributing a visible edge. Do not read the screen in this case.
        for (const auto& layer : before.layers) {
            if (layer.behind) break;
            if (IntersectRect(&contained, &layer.bounds, &around) && EqualRect(&contained, &around))
                return false;
        }
        if (std::none_of(before.layers.begin(), before.layers.end(),
                         [](const Layer& l) { return l.behind && !IsRectEmpty(&l.interior); }))
            return false;
        const RECT rects[] = {{around.left, around.top, around.right, box.top},
                              {around.left, box.bottom, around.right, around.bottom},
                              {around.left, box.top, box.left, box.bottom},
                              {box.right, box.top, around.right, box.bottom}};
        const bool geometryChanged = pad != depth || !EqualRect(&window, &box) || layers != before.layers;
        changed = geometryChanged;
        ScreenDC screen;
        if (!screen.value) return false;
        for (size_t i = 0; i < strips.size(); ++i) {
            RECT clipped{};
            IntersectRect(&clipped, &rects[i], &display.rcMonitor);
            const bool newClip = geometryChanged || !EqualRect(&strips[i].bounds, &clipped);
            if (newClip) changed = true;
            if (!strips[i].prepare(screen.value, clipped) || (newClip && !strips[i].setClip(before.layers)) ||
                !strips[i].capture(screen.value, changed))
                return false;
        }
        if (std::none_of(strips.begin(), strips.end(), [](const Strip& s) { return s.readable; })) return false;
        Scene after{hwnd, around, before.margin, false, {}};
        after.layers.reserve(256);
        RECT now{};
        if (!GetWindowRect(hwnd, &now) || !EqualRect(&now, &box) ||
            !EnumWindows(inspect, reinterpret_cast<LPARAM>(&after)) || !after.behind ||
            after.layers != before.layers)
            return false;
        layers = std::move(before.layers);
        window = box;
        pad = depth;
        return true;
    }
};

LiveBackdrop::LiveBackdrop() = default;
LiveBackdrop::~LiveBackdrop() = default;

bool LiveBackdrop::clear() {
    const bool old = !!frame_;
    frame_.reset();
    exact_ = {};
    return old;
}

bool LiveBackdrop::update(HWND widget, const RECT& clientOnScreen, int dpi) {
    const bool existed = !!frame_;
    bool changed = false;
    try {
        if (!frame_) frame_ = std::make_unique<Frame>();
        if (frame_->refresh(widget, clientOnScreen, dpi, changed)) return !existed || changed;
    } catch (const std::bad_alloc&) {
        // Invalid dimensions or allocation pressure should leave ordinary transparency.
    }
    frame_.reset();
    return existed;
}

BackdropSampler LiveBackdrop::sampler(BackdropSampler source) {
    exact_ = source;
    if (!frame_) return source;
    return {this, source.sample ? exact : nullptr, outside};
}
bool LiveBackdrop::exact(const void* context, float x, float y, COLORREF& result) {
    const auto& source = static_cast<const LiveBackdrop*>(context)->exact_;
    return source.sample && source.sample(source.context, x, y, result);
}

bool LiveBackdrop::outside(const void* context, float x, float y, float nx, float ny, float offset,
                           COLORREF& result) {
    const auto& frame = static_cast<const LiveBackdrop*>(context)->frame_;
    if (!frame || !(offset >= 0 && offset < frame->pad)) return false;
    const RECT& box = frame->window;
    POINT origin{static_cast<LONG>(std::floor(x)), static_cast<LONG>(std::floor(y))};
    if (!PtInRect(&box, origin)) return false;
    float exit = std::numeric_limits<float>::infinity();
    if (nx > .001f)
        exit = (box.right - x) / nx;
    else if (nx < -.001f)
        exit = (box.left - x) / nx;
    if (ny > .001f)
        exit = std::min(exit, (box.bottom - y) / ny);
    else if (ny < -.001f)
        exit = std::min(exit, (box.top - y) / ny);
    if (!(exit >= 0 && exit <= 2.f * frame->pad)) return false;
    const float distance = exit + offset + 1.5f;
    POINT endpoint{static_cast<LONG>(std::floor(x + nx * distance)),
                   static_cast<LONG>(std::floor(y + ny * distance))};
    if (PtInRect(&box, endpoint)) return false;
    HWND inner{}, outer{};
    for (const auto& layer : frame->layers) {
        if (!inner && PtInRect(&layer.bounds, origin)) {
            if (!layer.behind || !PtInRect(&layer.interior, origin)) return false;
            inner = layer.hwnd;
        }
        if (!outer && PtInRect(&layer.bounds, endpoint)) {
            if (!layer.behind || !PtInRect(&layer.interior, endpoint)) return false;
            outer = layer.hwnd;
        }
        if (inner && outer) break;
    }
    if (!inner || inner != outer) return false;
    for (const Strip& strip : frame->strips)
        if (strip.color(endpoint, result)) return true;
    return false;
}

} // namespace glass
