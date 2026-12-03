#define NOMINMAX
#include "layered_presenter.h"
#include "glass_controls.h"
#include "widget_surface.h"

#include <commctrl.h>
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

void paintScrollBar(HWND root, HWND list, bool vertical, Bitmap& frame, const WidgetSurface& surface) {
    const LONG_PTR style = GetWindowLongPtrW(list, GWL_STYLE);
    if (!(style & (vertical ? WS_VSCROLL : WS_HSCROLL))) return;
    SCROLLBARINFO bar{};
    bar.cbSize = sizeof(bar);
    const bool hasBar = GetScrollBarInfo(list, vertical ? OBJID_VSCROLL : OBJID_HSCROLL, &bar) &&
                        !(bar.rgstate[0] & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN)) &&
                        !IsRectEmpty(&bar.rcScrollBar);
    if (!hasBar) {
        // The physical nonclient gutter remains available if the accessibility
        // provider has not updated its bounds after a ListView layout change.
        RECT window{}, client{};
        if (!GetWindowRect(list, &window) || !GetClientRect(list, &client)) return;
        MapWindowPoints(list, HWND_DESKTOP, reinterpret_cast<POINT*>(&client), 2);
        bar.rcScrollBar = vertical ? RECT{client.right, client.top, window.right, client.bottom}
                                   : RECT{client.left, client.bottom, client.right, window.bottom};
    }
    RECT bounds = bar.rcScrollBar;
    MapWindowPoints(HWND_DESKTOP, root, reinterpret_cast<POINT*>(&bounds), 2);
    const int length = vertical ? bounds.bottom - bounds.top : bounds.right - bounds.left;
    const int width = vertical ? bounds.right - bounds.left : bounds.bottom - bounds.top;
    if (width <= 0 || length < 3) return;

    int first = bar.xyThumbTop, last = bar.xyThumbBottom;
    // The native thumb bounds already account for arrow buttons and tracking.
    // Only infer a thumb from the range when the theme omits usable bounds.
    if (!hasBar || first < 0 || last > length || last <= first) {
        SCROLLINFO info{};
        info.cbSize = sizeof(info);
        info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_TRACKPOS;
        bool hasRange = GetScrollInfo(list, vertical ? SB_VERT : SB_HORZ, &info) != FALSE;
        if (vertical && (!hasRange || info.nMax <= info.nMin)) {
            info.nMin = 0;
            info.nMax = ListView_GetItemCount(list) - 1;
            info.nPage = std::max(1, ListView_GetCountPerPage(list));
            info.nPos = info.nTrackPos = ListView_GetTopIndex(list);
        } else if (!hasRange) {
            return;
        }
        const auto range = static_cast<long long>(info.nMax) - info.nMin + 1;
        if (range <= std::max(1u, info.nPage)) return;
        const int button = hasBar && bar.dxyLineButton > 0 ? bar.dxyLineButton : width;
        const int arrow = std::clamp(button, 0, length / 2);
        const int track = length - 2 * arrow;
        if (track <= 0) return;
        const int span = std::clamp(static_cast<int>(track * static_cast<long long>(info.nPage) / range),
                                    std::min(width / 2 + 1, track), track);
        const int position = bar.rgstate[3] & STATE_SYSTEM_PRESSED ? info.nTrackPos : info.nPos;
        const auto limit = range - std::max(1u, info.nPage);
        const auto offset = std::clamp(static_cast<long long>(position) - info.nMin, 0LL, limit);
        first = arrow + static_cast<int>(offset * (track - span) / limit);
        last = first + span;
    }

    Graphics g(&frame);
    g.SetPageUnit(UnitPixel);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetClip(Rect(bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top));
    // Keep the native scrollbar's full hit area. The reference visual is just a
    // slim graphite thumb; focus and topmost/desktop mode do not restyle it.
    const float thickness = std::min({width * .55f, (last - first) * .9f, 4.f * surface.dpi / 96.f});
    const float cross = width * .5f;
    const float start = first + thickness * .5f, end = last - thickness * .5f;
    Pen thumb(surface.colors.dark ? Color(214, 162, 167, 172) : Color(217, 60, 65, 70), thickness);
    thumb.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    if (vertical)
        g.DrawLine(&thumb, bounds.left + cross, bounds.top + start, bounds.left + cross, bounds.top + end);
    else
        g.DrawLine(&thumb, bounds.left + start, bounds.top + cross, bounds.left + end, bounds.top + cross);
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
