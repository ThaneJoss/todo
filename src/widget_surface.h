#pragma once

#include <windows.h>
#include "glass_canvas.h"

class WidgetSurface {
public:
    glass::Layout layout{};
    glass::Theme colors{};
    int dpi = 96;
    bool inputFocused = false;

    WidgetSurface() = default;
    WidgetSurface(const WidgetSurface&) = delete;
    WidgetSurface& operator=(const WidgetSurface&) = delete;
    ~WidgetSurface();
    void invalidate() { dirty_ = true; }
    bool setLight(float x, float y);
    bool setBackdrop(glass::BackdropSampler sampler, POINT clientScreenOrigin);
    // This DC retains the cached top-down PARGB bitmap; borrow it only until
    // the next resize. Use a separate composition target for child controls.
    HDC prepare(HDC reference, int width, int height);
    bool sample(HWND child, HDC destination, RECT childArea, POINT destinationOrigin);
    void blit(HDC destination, int width, int height, RECT source, POINT origin);

private:
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ previous_{};
    DWORD* pixels_{};
    int width_ = 0, height_ = 0;
    bool dirty_ = true;
    glass::Light light_{};
    glass::BackdropSampler backdrop_{};
    POINT clientScreenOrigin_{};
    void release();
};
