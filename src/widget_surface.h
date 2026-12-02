#pragma once

#include <windows.h>
#include <string>
#include <vector>
#include "glass_canvas.h"

class WidgetSurface {
public:
    glass::Layout layout{};
    RECT statusRect{};
    glass::Theme colors{};
    float progress = 0;
    int dpi = 96;
    bool compact = false, inputFocused = false;
    std::wstring date, status;

    WidgetSurface() = default;
    WidgetSurface(const WidgetSurface&) = delete;
    WidgetSurface& operator=(const WidgetSurface&) = delete;
    ~WidgetSurface();
    void invalidate() { dirty_ = true; }
    void blit(HDC destination, int width, int height, RECT source, POINT origin);

private:
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ previous_{};
    DWORD* pixels_{};
    int width_ = 0, height_ = 0;
    bool dirty_ = true;
    RECT progressBounds_{};
    std::vector<DWORD> progressBackground_;
    float paintedProgress_ = -1;
    void release();
    void cacheProgressBackground();
    void updateProgress();
    static void drawHeader(Gdiplus::Graphics&, void*);
};
