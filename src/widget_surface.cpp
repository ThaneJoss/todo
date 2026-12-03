#define NOMINMAX
#include <windows.h>
#include <algorithm>
#include "widget_surface.h"

void WidgetSurface::release() {
    if (dc_ && previous_) SelectObject(dc_, previous_);
    if (bitmap_) DeleteObject(bitmap_);
    if (dc_) DeleteDC(dc_);
    dc_ = nullptr;
    bitmap_ = nullptr;
    previous_ = nullptr;
    pixels_ = nullptr;
}

WidgetSurface::~WidgetSurface() { release(); }

bool WidgetSurface::setLight(float x, float y) {
    x = std::clamp(x, 0.0f, 1.0f);
    y = std::clamp(y, 0.0f, 1.0f);
    if (x == light_.x && y == light_.y) return false;
    light_ = {x, y};
    invalidate();
    return true;
}

bool WidgetSurface::setBackdrop(glass::BackdropSampler sampler, POINT clientScreenOrigin) {
    const bool moved = (sampler.sample || sampler.outside) && (clientScreenOrigin_.x != clientScreenOrigin.x ||
                                                               clientScreenOrigin_.y != clientScreenOrigin.y);
    if (!moved && sampler.sample == backdrop_.sample && sampler.outside == backdrop_.outside &&
        sampler.context == backdrop_.context)
        return false;
    backdrop_ = sampler;
    clientScreenOrigin_ = clientScreenOrigin;
    invalidate();
    return true;
}

HDC WidgetSurface::prepare(HDC reference, int w, int h) {
    if (w <= 0 || h <= 0) return nullptr;
    if (w != width_ || h != height_ || !bitmap_) {
        release();
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* pixels = nullptr;
        dc_ = CreateCompatibleDC(reference);
        bitmap_ = CreateDIBSection(reference, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        if (!dc_ || !bitmap_ || !pixels) {
            release();
            return nullptr;
        }
        previous_ = SelectObject(dc_, bitmap_);
        pixels_ = static_cast<DWORD*>(pixels);
        width_ = w;
        height_ = h;
        dirty_ = true;
    }
    if (dirty_) {
        GdiFlush();
        glass::paint(reinterpret_cast<BYTE*>(pixels_), width_, height_, dpi, colors, layout, inputFocused,
                     nullptr, nullptr, light_, backdrop_, clientScreenOrigin_);
        dirty_ = false;
    }
    return dc_;
}

bool WidgetSurface::sample(HWND child, HDC destination, RECT childArea, POINT destinationOrigin) {
    const HWND root = GetAncestor(child, GA_ROOT);
    RECT client{};
    if (!root || !GetClientRect(root, &client) || IsRectEmpty(&childArea)) return false;
    const HDC background = prepare(destination, client.right, client.bottom);
    if (!background) return false;
    POINT source{childArea.left, childArea.top};
    MapWindowPoints(child, root, &source, 1);
    return BitBlt(destination, destinationOrigin.x, destinationOrigin.y, childArea.right - childArea.left,
                  childArea.bottom - childArea.top, background, source.x, source.y, SRCCOPY) != FALSE;
}

void WidgetSurface::blit(HDC dest, int w, int h, RECT source, POINT origin) {
    if (!IsRectEmpty(&source) && prepare(dest, w, h)) {
        BitBlt(dest, origin.x, origin.y, source.right - source.left, source.bottom - source.top, dc_,
               source.left, source.top, SRCCOPY);
    }
}
