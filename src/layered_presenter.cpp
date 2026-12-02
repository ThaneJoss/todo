#define NOMINMAX
#include "layered_presenter.h"
#include "glass_controls.h"
#include "widget_surface.h"

#include <objidl.h>
#include <oleacc.h>
#include <gdiplus.h>
#include <algorithm>

namespace {
using namespace Gdiplus;

bool isOwnerDrawButton(HWND control) {
    if ((GetWindowLongPtrW(control, GWL_STYLE) & BS_TYPEMASK) != BS_OWNERDRAW) return false;
    wchar_t name[16]{};
    return GetClassNameW(control, name, 16) && _wcsicmp(name, L"Button") == 0;
}

bool printButton(HWND root, HWND control, HDC dc, RECT client) {
    auto state = SendMessageW(control, BM_GETSTATE, 0, 0);
    auto ui = SendMessageW(control, WM_QUERYUISTATE, 0, 0);
    DRAWITEMSTRUCT item{};
    item.CtlType = ODT_BUTTON;
    item.CtlID = GetDlgCtrlID(control);
    item.itemAction = ODA_DRAWENTIRE;
    if (state & BST_PUSHED) item.itemState |= ODS_SELECTED;
    if (state & BST_FOCUS) item.itemState |= ODS_FOCUS;
    if (!IsWindowEnabled(control)) item.itemState |= ODS_DISABLED;
    if (ui & UISF_HIDEFOCUS) item.itemState |= ODS_NOFOCUSRECT;
    if (ui & UISF_HIDEACCEL) item.itemState |= ODS_NOACCEL;
    item.hwndItem = control;
    item.hDC = dc;
    item.rcItem = client;
    // The same owner-draw handler samples the parent surface and applies the
    // button's real hover, press and animation state in both rendering modes.
    return SendMessageW(root, WM_DRAWITEM, item.CtlID, reinterpret_cast<LPARAM>(&item)) != 0;
}

bool printControl(HWND root, HWND control, HWND input, HWND list, HDC dc, WidgetSurface& surface,
                  bool caretOn) {
    RECT client{};
    if (!GetClientRect(control, &client)) return false;
    if (IsRectEmpty(&client)) return true;
    POINT origin{};
    MapWindowPoints(control, root, &origin, 1);
    int saved = SaveDC(dc);
    if (!saved) return false;
    bool painted = SetViewportOrgEx(dc, origin.x, origin.y, nullptr) != FALSE &&
                   IntersectClipRect(dc, 0, 0, client.right, client.bottom) != ERROR;
    if (painted) {
        if (control == input)
            painted = glass::paintEntry(input, surface, dc, caretOn);
        else if (control == list)
            SendMessageW(list, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
        else
            painted = printButton(root, control, dc, client);
    }
    RestoreDC(dc, saved);
    return painted;
}

Color tint(COLORREF color, BYTE alpha) {
    return Color(alpha, GetRValue(color), GetGValue(color), GetBValue(color));
}

void paintScrollBar(HWND root, HWND list, bool vertical, Bitmap& frame, const WidgetSurface& surface) {
    const LONG_PTR style = GetWindowLongPtrW(list, GWL_STYLE);
    if (!(style & (vertical ? WS_VSCROLL : WS_HSCROLL))) return;
    SCROLLBARINFO bar{};
    bar.cbSize = sizeof(bar);
    if (!GetScrollBarInfo(list, vertical ? OBJID_VSCROLL : OBJID_HSCROLL, &bar) ||
        (bar.rgstate[0] & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN)))
        return;
    SCROLLINFO info{};
    info.cbSize = sizeof(info);
    info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_TRACKPOS;
    if (!GetScrollInfo(list, vertical ? SB_VERT : SB_HORZ, &info)) return;

    RECT bounds = bar.rcScrollBar;
    MapWindowPoints(HWND_DESKTOP, root, reinterpret_cast<POINT*>(&bounds), 2);
    const int length = vertical ? bounds.bottom - bounds.top : bounds.right - bounds.left;
    const int width = vertical ? bounds.right - bounds.left : bounds.bottom - bounds.top;
    if (width <= 0 || length < 3) return;
    const int arrow = std::clamp(bar.dxyLineButton, 0, length / 2);
    const int track = length - 2 * arrow;
    const auto range = static_cast<long long>(info.nMax) - info.nMin + 1;
    if (track <= 0 || range <= std::max(1u, info.nPage)) return;

    int first = bar.xyThumbTop, last = bar.xyThumbBottom;
    // Use the positions supplied by the native scrollbar (including thumb
    // tracking). Some themes omit them but still publish range and page.
    if (first < arrow || last > length - arrow || last <= first) {
        const int span = std::clamp(static_cast<int>(track * static_cast<long long>(info.nPage) / range),
                                    std::min(width / 2 + 1, track), track);
        const int position = bar.rgstate[3] & STATE_SYSTEM_PRESSED ? info.nTrackPos : info.nPos;
        const auto limit = range - std::max(1u, info.nPage);
        const auto offset = std::clamp(static_cast<long long>(position) - info.nMin, 0LL, limit);
        first = arrow + static_cast<int>(offset * (track - span) / limit);
        last = first + span;
    }

    Graphics g(&frame);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetClip(Rect(bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top));
    // Draw in scrollbar-local coordinates: x runs across it, y along it.
    auto point = [&](float x, float y) -> PointF {
        return vertical ? PointF(bounds.left + x, bounds.top + y) : PointF(bounds.left + y, bounds.top + x);
    };
    auto segment = [&](Pen& pen, float x1, float y1, float x2, float y2) {
        g.DrawLine(&pen, point(x1, y1), point(x2, y2));
    };
    const float scale = surface.dpi / 96.f;
    const float center = width * .5f;
    const bool active = (bar.rgstate[3] & (STATE_SYSTEM_PRESSED | STATE_SYSTEM_HOTTRACKED)) != 0;
    Pen rail(tint(surface.colors.edge, 120), std::min(width * .5f, 2.f * scale));
    rail.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    segment(rail, center, arrow + .5f, center, length - arrow - .5f);
    const float weight = std::min({width * .55f, (last - first) * .9f, 5.f * scale});
    Pen thumb(tint(active ? surface.colors.accent : surface.colors.muted, active ? 245 : 197), weight);
    thumb.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    segment(thumb, center, first + weight / 2, center, last - weight / 2);
    if (arrow > 0) {
        const float arm = std::min({2.5f * scale, width * .23f, arrow * .23f});
        for (int i = 0; i < 2; ++i) {
            const int part = i == 0 ? 1 : 5;
            const float direction = i == 0 ? -1.f : 1.f;
            const float y = i == 0 ? arrow * .5f : length - arrow * .5f;
            Pen pen(tint(surface.colors.muted, bar.rgstate[part] & STATE_SYSTEM_UNAVAILABLE ? 85 : 194),
                    std::max(1.f, scale));
            pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            segment(pen, center - arm, y - direction * arm / 2, center, y + direction * arm / 2);
            segment(pen, center, y + direction * arm / 2, center + arm, y - direction * arm / 2);
        }
    }
    g.Flush(FlushIntentionSync);
}
} // namespace

LayeredPresenter::~LayeredPresenter() { release(); }

void LayeredPresenter::release() {
    if (dc_ && previous_) SelectObject(dc_, previous_);
    if (dib_) DeleteObject(dib_);
    if (dc_) DeleteDC(dc_);
    dc_ = nullptr;
    dib_ = nullptr;
    previous_ = nullptr;
    pixels_ = nullptr;
    size_ = {};
}

bool LayeredPresenter::resize(int width, int height) {
    if (dib_ && size_.cx == width && size_.cy == height) return true;
    release();
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    dc_ = CreateCompatibleDC(nullptr);
    if (!dc_) return false;
    void* data = nullptr;
    dib_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &data, nullptr, 0);
    if (dib_ && data) previous_ = SelectObject(dc_, dib_);
    if (!previous_ || previous_ == HGDI_ERROR) {
        previous_ = nullptr;
        release();
        return false;
    }
    pixels_ = static_cast<BYTE*>(data);
    size_ = {width, height};
    return true;
}

bool LayeredPresenter::present(HWND root, WidgetSurface& surface, HWND input, HWND list, bool caretOn) {
    RECT client{};
    if (!GetClientRect(root, &client) || IsRectEmpty(&client)) return false;
    if (!resize(client.right, client.bottom)) return false;
    HDC backing = surface.prepare(dc_, size_.cx, size_.cy);
    if (!backing || !BitBlt(dc_, 0, 0, size_.cx, size_.cy, backing, 0, 0, SRCCOPY)) return false;

    HWND first = GetWindow(root, GW_CHILD);
    for (HWND child = first ? GetWindow(first, GW_HWNDLAST) : nullptr; child;
         child = GetWindow(child, GW_HWNDPREV)) {
        if (!(GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE)) continue;
        // Status and header were already rendered in the parent surface.
        if (child != input && child != list && !isOwnerDrawButton(child)) continue;
        if (!printControl(root, child, input, list, dc_, surface, caretOn)) return false;
        if (child == list && (GetWindowLongPtrW(list, GWL_STYLE) & (WS_VSCROLL | WS_HSCROLL))) {
            GdiFlush();
            Bitmap frame(size_.cx, size_.cy, size_.cx * 4, PixelFormat32bppPARGB, pixels_);
            paintScrollBar(root, list, true, frame, surface);
            paintScrollBar(root, list, false, frame, surface);
        }
    }
    GdiFlush();
    POINT origin{};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    // Movement is owned by the system's drag loop. Passing a null destination
    // point keeps its current position while replacing the pixels and size.
    return UpdateLayeredWindow(root, nullptr, nullptr, &size_, dc_, &origin, 0, &blend, ULW_ALPHA) != FALSE;
}
