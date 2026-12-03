#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include "widget_surface.h"
#include "glass_text.h"

namespace {
Gdiplus::Color color(COLORREF value) {
    return Gdiplus::Color(255, GetRValue(value), GetGValue(value), GetBValue(value));
}

void label(Gdiplus::Graphics& g, const Gdiplus::FontFamily* family, const std::wstring& text, float size,
           bool bold, COLORREF ink, Gdiplus::RectF bounds, const glass::Theme& theme) {
    using namespace Gdiplus;
    Font font(family, size, bold ? FontStyleBold : FontStyleRegular, UnitPixel);
    StringFormat format(StringFormat::GenericTypographic());
    format.SetFormatFlags(StringFormatFlagsNoWrap);
    format.SetLineAlignment(StringAlignmentCenter);
    format.SetTrimming(StringTrimmingEllipsisCharacter);
    glass::drawLegibleText(g, text.c_str(), -1, font, bounds, format, ink, theme);
}
} // namespace

void WidgetSurface::drawHeader(Gdiplus::Graphics& g, void* context) {
    using namespace Gdiplus;
    auto& s = *static_cast<WidgetSurface*>(context);
    FontFamily yahei(L"Microsoft YaHei UI"), noto(L"Noto Sans CJK SC");
    const FontFamily* face = yahei.GetLastStatus() == Ok
                                 ? &yahei
                                 : (noto.GetLastStatus() == Ok ? &noto : FontFamily::GenericSansSerif());
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    const float scale = s.dpi / 96.f;
    const float top = s.compact ? 17.f : 21.f;
    Pen pen(color(s.colors.muted), 1.5f);
    pen.SetLineJoin(LineJoinRound);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    const float x = 23.f, y = top + 5.f;
    g.DrawRectangle(&pen, x, y + 1, 13.f, 12.f);
    g.DrawLine(&pen, x, y + 5, x + 13, y + 5);
    g.DrawLine(&pen, x + 3, y - 1, x + 3, y + 3);
    g.DrawLine(&pen, x + 10, y - 1, x + 10, y + 3);
    label(g, face, s.date, 13.5f, true, s.colors.muted, RectF(44.f, top - 1, s.width_ / scale - 217.f, 24.f),
          s.colors);
    label(g, face, L"待办清单", s.compact ? 26.f : 34.f, true, s.colors.ink,
          RectF(21.f, s.compact ? 38.f : 58.f, s.width_ / scale - 45.f, s.compact ? 33.f : 48.f), s.colors);
    const RECT& r = s.statusRect;
    label(g, face, s.status, 14.f, true, s.colors.muted,
          RectF(r.left / scale, r.top / scale, (r.right - r.left) / scale, (r.bottom - r.top) / scale),
          s.colors);
}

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
    const bool moved = sampler.sample && (clientScreenOrigin_.x != clientScreenOrigin.x ||
                                          clientScreenOrigin_.y != clientScreenOrigin.y);
    if (!moved && sampler.sample == backdrop_.sample && sampler.context == backdrop_.context) return false;
    backdrop_ = sampler;
    clientScreenOrigin_ = clientScreenOrigin;
    invalidate();
    return true;
}

void WidgetSurface::cacheProgressBackground() {
    const RECT bounds{0, 0, width_, height_};
    IntersectRect(&progressBounds_, &layout.progress, &bounds);
    const int w = progressBounds_.right - progressBounds_.left;
    const int h = progressBounds_.bottom - progressBounds_.top;
    progressBackground_.resize(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y) {
        const DWORD* row =
            pixels_ + static_cast<size_t>(progressBounds_.top + y) * width_ + progressBounds_.left;
        std::copy_n(row, w, progressBackground_.data() + static_cast<size_t>(y) * w);
    }
    paintedProgress_ = -1;
}

void WidgetSurface::updateProgress() {
    if (paintedProgress_ == progress) return;
    if (progressBackground_.empty()) {
        paintedProgress_ = progress;
        return;
    }
    const int w = progressBounds_.right - progressBounds_.left;
    const int h = progressBounds_.bottom - progressBounds_.top;
    DWORD* first = pixels_ + static_cast<size_t>(progressBounds_.top) * width_ + progressBounds_.left;
    for (int y = 0; y < h; ++y)
        std::copy_n(progressBackground_.data() + static_cast<size_t>(y) * w, w,
                    first + static_cast<size_t>(y) * width_);
    RECT track = layout.progress;
    OffsetRect(&track, -progressBounds_.left, -progressBounds_.top);
    glass::paintProgress(reinterpret_cast<BYTE*>(first), w, h, width_ * sizeof(DWORD), track, colors, progress);
    paintedProgress_ = progress;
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
    if (dirty_ || paintedProgress_ != progress) {
        // A preceding BitBlt can still be reading this DIB on the GDI batch.
        GdiFlush();
        if (dirty_) {
            glass::paint(reinterpret_cast<BYTE*>(pixels_), w, h, dpi, colors, layout, inputFocused, drawHeader,
                         this, light_, backdrop_, clientScreenOrigin_);
            cacheProgressBackground();
            dirty_ = false;
        }
        updateProgress();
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
