#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "task_list_view.h"
#include "task_store.h"
#include <objidl.h>
#include <gdiplus.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>

namespace glass {
namespace {
using namespace Gdiplus;
constexpr UINT_PTR timerId = 0xD371;
constexpr ULONGLONG duration = 155;

Color tone(COLORREF c, BYTE alpha = 255) { return Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c)); }
Color blend(COLORREF a, COLORREF b, float t) {
    const auto mix = [t](BYTE x, BYTE y) { return static_cast<BYTE>(x + (y - x) * t); };
    return Color(255, mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)),
                 mix(GetBValue(a), GetBValue(b)));
}
void roundBox(Graphics& g, RectF r, float radius, Brush* fill, Pen* line = nullptr) {
    if (r.Width <= 0 || r.Height <= 0) return;
    const float d = std::min({2.f * radius, r.Width, r.Height});
    GraphicsPath p;
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
    p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
    p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
    p.CloseFigure();
    if (fill) g.FillPath(fill, &p);
    if (line) g.DrawPath(line, &p);
}
void tickStroke(Graphics& g, Pen& pen, float x, float y, float r, float t) {
    const PointF a(x - r * .52f, y - r * .01f), b(x - r * .12f, y + r * .35f), c(x + r * .57f, y - r * .42f);
    const auto segment = [&](PointF from, PointF to, float amount) {
        if (amount <= 0.f) return;
        amount = std::min(1.f, amount);
        g.DrawLine(&pen, from, PointF(from.X + (to.X - from.X) * amount, from.Y + (to.Y - from.Y) * amount));
    };
    pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    segment(a, b, t / .35f);
    segment(b, c, (t - .35f) / .65f);
}
// Some GDI+ display drivers render stroked ellipses as hard-edged polygons.
// Rasterize only the icon at 4x, then average its 16 samples per screen pixel.
template <class Paint>
void drawIcon(HDC dc, int x, int y, int width, int height, COLORREF background, std::vector<DWORD>& output,
              Paint paint) {
    if (width <= 0 || height <= 0) return;
    if (output.empty()) {
        constexpr int samples = 4;
        const int sw = width * samples, sh = height * samples;
        std::vector<DWORD> high(static_cast<size_t>(sw) * sh);
        {
            Bitmap bitmap(sw, sh, sw * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE*>(high.data()));
            Graphics g(&bitmap);
            g.Clear(tone(background));
            g.SetPageUnit(UnitPixel);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.ScaleTransform(samples, samples);
            paint(g);
            g.Flush(FlushIntentionSync);
        }
        output.resize(static_cast<size_t>(width) * height);
        for (int dy = 0; dy < height; ++dy) {
            for (int dx = 0; dx < width; ++dx) {
                unsigned r = 0, green = 0, b = 0;
                for (int iy = 0; iy < samples; ++iy) {
                    const auto* row = high.data() + (dy * samples + iy) * sw + dx * samples;
                    for (int ix = 0; ix < samples; ++ix) {
                        r += (row[ix] >> 16) & 255;
                        green += (row[ix] >> 8) & 255;
                        b += row[ix] & 255;
                    }
                }
                output[dy * width + dx] =
                    0xff000000u | (((r + 8) / 16) << 16) | (((green + 8) / 16) << 8) | ((b + 8) / 16);
            }
        }
    }
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    SetDIBitsToDevice(dc, x, y, width, height, 0, 0, 0, height, output.data(), &info, DIB_RGB_COLORS);
}
} // namespace

float TaskListView::Transition::value(ULONGLONG now) const {
    float t = std::min(1.f, static_cast<float>(now - start) / duration);
    t = t * t * (3.f - 2.f * t);
    return from + (to - from) * t;
}

TaskListView::~TaskListView() {
    if (list_) {
        RemoveWindowSubclass(list_, subclass, reinterpret_cast<UINT_PTR>(this));
        release();
    }
}

bool TaskListView::attach(HWND list, const std::vector<Task>& tasks) {
    if (list_ || !list ||
        !SetWindowSubclass(list, subclass, reinterpret_cast<UINT_PTR>(this), reinterpret_cast<DWORD_PTR>(this)))
        return false;
    list_ = list;
    tasks_ = &tasks;
    tip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, 0,
                           0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (tip_) {
        TOOLINFOW tool{sizeof(tool)};
        tool.uFlags = TTF_SUBCLASS;
        tool.hwnd = list;
        tool.uId = 1;
        tool.lpszText = const_cast<wchar_t*>(L"");
        SendMessageW(tip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
    }
    return true;
}

void TaskListView::configure(const Theme& theme, int dpi, HFONT font, bool animate) {
    if (!list_) return;
    theme_ = theme;
    for (auto& pixels : checkPixels_) pixels.clear();
    emptyPixels_.clear();
    font_ = font;
    dpi = std::max(1, dpi);
    if (!spacer_ || dpi != dpi_) {
        dpi_ = dpi;
        adjustRowHeight();
    }
    animate_ = animate && !theme.highContrast;
    if (!animate_) stopAnimations();
    ListView_SetBkColor(list_, theme.panel);
    ListView_SetTextBkColor(list_, theme.panel);
    if (tip_) SendMessageW(tip_, TTM_SETMAXTIPWIDTH, 0, px(340));
    hideTip();
    InvalidateRect(list_, nullptr, FALSE);
}

void TaskListView::setCompact(bool compact) {
    if (compact == compact_) return;
    compact_ = compact;
    if (list_) {
        adjustRowHeight();
        hideTip();
        InvalidateRect(list_, nullptr, FALSE);
    }
}
void TaskListView::adjustRowHeight() {
    // Report view derives row height from the small image list. This reserves
    // vertical space without changing the native checkbox state images.
    HIMAGELIST next = ImageList_Create(1, px(compact_ ? 34 : 46), ILC_COLOR32, 1, 1);
    if (next) {
        HIMAGELIST old = ListView_SetImageList(list_, next, LVSIL_SMALL);
        if (spacer_)
            ImageList_Destroy(spacer_);
        else
            previousImages_ = old;
        spacer_ = next;
    }
}

void TaskListView::completionChanged(int row, bool done) {
    if (!list_ || row < 0 || row >= static_cast<int>(tasks_->size())) return;
    const auto id = (*tasks_)[row].id;
    const auto now = GetTickCount64();
    float from = done ? 0.f : 1.f;
    auto existing = std::find_if(transitions_.begin(), transitions_.end(),
                                 [id](const Transition& t) { return t.id == id; });
    if (existing != transitions_.end()) {
        from = existing->value(now);
        transitions_.erase(existing);
    }
    if (animate_ && IsWindowVisible(list_) && !IsIconic(GetAncestor(list_, GA_ROOT))) {
        transitions_.push_back({id, row, from, done ? 1.f : 0.f, now});
        if (!ticking_) ticking_ = SetTimer(list_, timerId, 16, nullptr) != 0;
        if (!ticking_) transitions_.clear();
    }
    ListView_RedrawItems(list_, row, row);
}
void TaskListView::stopAnimations() {
    if (ticking_) KillTimer(list_, timerId);
    ticking_ = false;
    transitions_.clear();
}
void TaskListView::advance() {
    const auto now = GetTickCount64();
    for (const auto& t : transitions_) ListView_RedrawItems(list_, t.row, t.row);
    transitions_.erase(std::remove_if(transitions_.begin(), transitions_.end(),
                                      [now](const Transition& t) { return now - t.start >= duration; }),
                       transitions_.end());
    if (transitions_.empty() || !IsWindowVisible(list_) || IsIconic(GetAncestor(list_, GA_ROOT)))
        stopAnimations();
}
void TaskListView::refreshed() {
    if (!list_) return;
    stopAnimations();
    hideTip();
    pressed_ = false;
    if (GetCapture() == list_) ReleaseCapture();
    InvalidateRect(list_, nullptr, FALSE);
}
void TaskListView::release() {
    stopAnimations();
    if (tip_ && IsWindow(tip_)) DestroyWindow(tip_);
    tip_ = nullptr;
    if (spacer_) {
        ListView_SetImageList(list_, previousImages_, LVSIL_SMALL);
        ImageList_Destroy(spacer_);
        spacer_ = nullptr;
    }
    list_ = nullptr;
}
int TaskListView::hitRow(POINT p, bool checkOnly) const {
    if (p.x < 0 || (checkOnly && p.x >= px(44))) return -1;
    LVHITTESTINFO ht{};
    ht.pt = p;
    const int row = ListView_HitTest(list_, &ht);
    if (row < 0 || row >= static_cast<int>(tasks_->size())) return -1;
    RECT r{};
    if (!ListView_GetItemRect(list_, row, &r, LVIR_BOUNDS) || p.y < r.top || p.y >= r.bottom) return -1;
    return row;
}
void TaskListView::hideTip() {
    if (!tip_ || tipRow_ == -1) return;
    TOOLINFOW tool{sizeof(tool)};
    tool.hwnd = list_;
    tool.uId = 1;
    SendMessageW(tip_, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&tool));
    SendMessageW(tip_, TTM_POP, 0, 0);
    tipRow_ = -1;
}
void TaskListView::updateTip(POINT p) {
    if (!tip_) return;
    const int row = p.x < px(46) ? -1 : hitRow(p, false);
    if (row == tipRow_) return;
    hideTip();
    if (row < 0) return;
    RECT r{}, client{};
    if (!ListView_GetItemRect(list_, row, &r, LVIR_BOUNDS)) return;
    GetClientRect(list_, &client);
    r.left = px(46);
    r.right = client.right - px(14);
    const auto& title = (*tasks_)[row].title;
    HDC dc = GetDC(list_);
    if (!dc) return;
    auto old = SelectObject(dc, font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT));
    SIZE size{};
    GetTextExtentPoint32W(dc, title.data(), static_cast<int>(title.size()), &size);
    SelectObject(dc, old);
    ReleaseDC(list_, dc);
    if (size.cx <= r.right - r.left) return;
    tipText_ = title;
    tipRow_ = row;
    TOOLINFOW tool{sizeof(tool)};
    tool.hwnd = list_;
    tool.uId = 1;
    tool.rect = r;
    tool.lpszText = tipText_.data();
    SendMessageW(tip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&tool));
    SendMessageW(tip_, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&tool));
    TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, list_, 0};
    TrackMouseEvent(&track);
}

void TaskListView::drawRow(HDC dc, int row, const RECT& bounds) {
    if (row < 0 || row >= static_cast<int>(tasks_->size())) return;
    const Task& task = (*tasks_)[row];
    RECT client{};
    GetClientRect(list_, &client);
    RECT r{client.left, bounds.top, client.right, bounds.bottom};
    const UINT state = ListView_GetItemState(list_, row, LVIS_SELECTED | LVIS_FOCUSED);
    const bool selected = (state & LVIS_SELECTED) != 0;
    const bool focus = (state & LVIS_FOCUSED) && GetFocus() == list_ &&
                       !(SendMessageW(list_, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const COLORREF selection = theme_.highContrast ? GetSysColor(COLOR_HIGHLIGHT) : theme_.selected;
    const COLORREF ink = selected && theme_.highContrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) : theme_.ink;
    const COLORREF muted = selected && theme_.highContrast ? ink : theme_.muted;
    const COLORREF accent = selected && theme_.highContrast ? ink : theme_.accent;
    float amount = task.done ? 1.f : 0.f;
    auto current = std::find_if(transitions_.begin(), transitions_.end(),
                                [&](const Transition& t) { return t.id == task.id; });
    if (current != transitions_.end()) amount = current->value(GetTickCount64());

    const float scale = dpi_ / 96.f;
    const float radius = 9 * scale;
    {
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        SolidBrush surface(tone(theme_.panel));
        g.FillRectangle(&surface, Rect(static_cast<int>(r.left), static_cast<int>(r.top),
                                       static_cast<int>(r.right - r.left), static_cast<int>(r.bottom - r.top)));
        if (selected) {
            SolidBrush fill(tone(selection));
            roundBox(g,
                     RectF(static_cast<float>(px(3)), static_cast<float>(r.top + px(2)),
                           static_cast<float>(r.right - px(6)), static_cast<float>(r.bottom - r.top - px(4))),
                     9 * scale, &fill);
        } else if (row + 1 < static_cast<int>(tasks_->size())) {
            Pen separator(tone(theme_.edge, theme_.highContrast ? 255 : 130), std::max(1.f, scale * .7f));
            g.DrawLine(&separator, static_cast<float>(px(46)), r.bottom - .5f,
                       static_cast<float>(r.right - px(12)), r.bottom - .5f);
        }
    }
    const COLORREF base = selected ? selection : theme_.panel;
    const bool pressed = pressed_ && pressedId_ == task.id && !theme_.highContrast;
    const int extent = px(13) + 1;
    const int key = (selected ? 1 : 0) + (pressed ? 2 : 0) + (amount == 1.f ? 4 : 0);
    std::vector<DWORD> animated;
    auto& pixels = (amount == 0.f || amount == 1.f) ? checkPixels_[key] : animated;
    drawIcon(dc, px(24) - extent, (r.top + r.bottom) / 2 - extent, 2 * extent, 2 * extent, base, pixels,
             [&](Graphics& g) {
                 const float c = static_cast<float>(extent);
                 if (pressed) {
                     const float outer = radius + 3 * scale;
                     SolidBrush halo(tone(accent, 42));
                     g.FillEllipse(&halo, c - outer, c - outer, 2 * outer, 2 * outer);
                 }
                 SolidBrush fill(blend(base, accent, amount));
                 Pen outline(blend(muted, accent, amount), scale * 1.45f);
                 g.FillEllipse(&fill, c - radius, c - radius, 2 * radius, 2 * radius);
                 g.DrawEllipse(&outline, c - radius, c - radius, 2 * radius, 2 * radius);
                 const COLORREF check =
                     theme_.highContrast ? base : (theme_.dark ? RGB(17, 32, 33) : RGB(255, 255, 255));
                 if (amount > .02f) {
                     Pen mark(tone(check), scale * 1.75f);
                     tickStroke(g, mark, c, c, radius, amount);
                 }
             });

    RECT text{px(46), r.top, r.right - px(14), r.bottom};
    RECT clip = text;
    const int saved = SaveDC(dc);
    IntersectClipRect(dc, clip.left, clip.top, clip.right, clip.bottom);
    SelectObject(dc, font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, blend(ink, muted, amount).ToCOLORREF());
    DrawTextW(dc, task.title.data(), static_cast<int>(task.title.size()), &text,
              DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (amount > 0 && !task.title.empty()) {
        SIZE size{};
        GetTextExtentPoint32W(dc, task.title.data(), static_cast<int>(task.title.size()), &size);
        const int width = std::min<int>(size.cx, text.right - text.left);
        const int y = (r.top + r.bottom) / 2;
        const COLORREF stroke = blend(ink, muted, amount).ToCOLORREF();
        SetDCPenColor(dc, stroke);
        SelectObject(dc, GetStockObject(DC_PEN));
        MoveToEx(dc, text.left, y, nullptr);
        LineTo(dc, text.left + static_cast<int>(width * amount), y);
    }
    RestoreDC(dc, saved);
    if (focus) {
        RECT frame{px(5), r.top + px(3), r.right - px(5), r.bottom - px(3)};
        if (theme_.highContrast)
            DrawFocusRect(dc, &frame);
        else {
            Graphics g(dc);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            Pen edge(tone(theme_.accent, 200), scale * 1.3f);
            roundBox(g,
                     RectF(static_cast<float>(frame.left), static_cast<float>(frame.top),
                           static_cast<float>(frame.right - frame.left),
                           static_cast<float>(frame.bottom - frame.top)),
                     8 * scale, nullptr, &edge);
        }
    }
}

void TaskListView::drawEmpty(HDC dc, RECT r) {
    const float w = static_cast<float>(r.right), h = static_cast<float>(r.bottom);
    const float s = dpi_ / 96.f;
    const bool withIcon = h >= 100 * s;
    const float cx = w * .5f, cy = h * .5f - (withIcon ? 15 * s : 0.f);
    {
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        SolidBrush bg(tone(theme_.panel));
        g.FillRectangle(&bg, 0.f, 0.f, w, h);
    }
    if (withIcon) {
        const int halfWidth = px(36) + 1, halfHeight = px(28) + 1;
        drawIcon(dc, static_cast<int>(cx) - halfWidth, static_cast<int>(cy) - halfHeight, 2 * halfWidth,
                 2 * halfHeight, theme_.panel, emptyPixels_, [&](Graphics& g) {
                     g.TranslateTransform(static_cast<float>(halfWidth), static_cast<float>(halfHeight));
                     g.ScaleTransform(s, s);
                     SolidBrush wash(tone(theme_.accent, theme_.highContrast ? 0 : 14));
                     g.FillEllipse(&wash, -34.f, -26.f, 68.f, 52.f);
                     const auto rear = g.Save();
                     g.RotateTransform(-13.f);
                     SolidBrush back(tone(theme_.selected));
                     Pen thin(tone(theme_.edge), 1.f);
                     roundBox(g, RectF(-17.f, -20.f, 32.f, 38.f), 5.f, &back, &thin);
                     g.Restore(rear);
                     g.RotateTransform(5.f);
                     SolidBrush face(tone(theme_.field));
                     Pen edge(tone(theme_.highContrast ? theme_.ink : theme_.edge), 1.4f);
                     roundBox(g, RectF(-14.f, -21.f, 33.f, 40.f), 6.f, &face, &edge);
                     SolidBrush mark(tone(theme_.accent));
                     Pen line(tone(theme_.muted), 1.6f);
                     line.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                     g.FillEllipse(&mark, -8.f, -9.f, 7.f, 7.f);
                     Pen check(tone(theme_.field), 1.f);
                     tickStroke(g, check, -4.5f, -5.5f, 3.f, 1.f);
                     g.DrawLine(&line, 3.f, -5.f, 11.f, -5.f);
                     g.DrawEllipse(&line, -7.5f, 3.f, 6.f, 6.f);
                     g.DrawLine(&line, 3.f, 6.f, 9.f, 6.f);
                 });
    }
    auto old = SelectObject(dc, font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, theme_.muted);
    if (withIcon) {
        r.top = static_cast<int>(cy + 23 * s);
        r.bottom = r.top + px(29);
    }
    DrawTextW(dc, L"暂无待办", -1, &r, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    SelectObject(dc, old);
}

void TaskListView::drawOpaque(HDC dc, const RECT& clip) {
    RECT client{};
    GetClientRect(list_, &client);
    if (!dc || IsRectEmpty(&clip) || IsRectEmpty(&client)) return;
    // Use an actual opaque source pixel: GDI's solid brushes leave the alpha
    // byte unspecified on a window with DWM redirection-bitmap alpha enabled.
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = info.bmiHeader.biHeight = 1;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    const DWORD panel = 0xff000000u | (GetRValue(theme_.panel) << 16) | (GetGValue(theme_.panel) << 8) |
                        GetBValue(theme_.panel);
    StretchDIBits(dc, clip.left, clip.top, clip.right - clip.left, clip.bottom - clip.top, 0, 0, 1, 1, &panel,
                  &info, DIB_RGB_COLORS, SRCCOPY);

    const int count = ListView_GetItemCount(list_);
    int row = count ? std::max(0, ListView_GetTopIndex(list_)) : -1;
    RECT band{};
    if (count) {
        if (!ListView_GetItemRect(list_, row, &band, LVIR_BOUNDS)) return;
    } else {
        const int height = std::min<int>(client.bottom, px(118));
        band.top = (client.bottom - height) / 2;
        band.bottom = band.top + height;
    }
    const int height = band.bottom - band.top;
    if (height <= 0) return;
    const int width = client.right;
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    // One row-sized DIB serves all dirty rows. For the empty state it covers
    // only the central illustration and label, even on a maximized widget.
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP dib = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (mem && dib && bits) {
        auto previous = SelectObject(mem, dib);
        const RECT local{0, 0, width, height};
        while (band.top < clip.bottom) {
            if (band.bottom > clip.top) {
                if (count)
                    drawRow(mem, row, local);
                else
                    drawEmpty(mem, local);
                GdiFlush();
                auto pixels = static_cast<DWORD*>(bits);
                for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i) pixels[i] |= 0xff000000u;
                BitBlt(dc, 0, band.top, width, height, mem, 0, 0, SRCCOPY);
            }
            if (!count || ++row >= count || !ListView_GetItemRect(list_, row, &band, LVIR_BOUNDS)) break;
        }
        SelectObject(mem, previous);
    } else if (!count) {
        drawEmpty(dc, client);
    } else {
        while (band.top < clip.bottom) {
            if (band.bottom > clip.top) drawRow(dc, row, band);
            if (++row >= count || !ListView_GetItemRect(list_, row, &band, LVIR_BOUNDS)) break;
        }
    }
    if (dib) DeleteObject(dib);
    if (mem) DeleteDC(mem);
}

bool TaskListView::onNotify(const NMHDR* notification, LRESULT& result) {
    if (!list_ || !notification || notification->hwndFrom != list_ || notification->code != NM_CUSTOMDRAW)
        return false;
    auto* cd = reinterpret_cast<const NMLVCUSTOMDRAW*>(notification);
    if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) {
        result = CDRF_NOTIFYITEMDRAW;
        return true;
    }
    if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
        const int row = static_cast<int>(cd->nmcd.dwItemSpec);
        RECT bounds = cd->nmcd.rc;
        ListView_GetItemRect(list_, row, &bounds, LVIR_BOUNDS);
        drawRow(cd->nmcd.hdc, row, bounds);
        result = CDRF_SKIPDEFAULT;
        return true;
    }
    return false;
}

LRESULT CALLBACK TaskListView::subclass(HWND wnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& self = *reinterpret_cast<TaskListView*>(data);
    switch (msg) {
    case WM_PAINT:
        if (self.list_ && self.tasks_ && (self.theme_.backdrop || ListView_GetItemCount(wnd) == 0)) {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(wnd, &ps);
            if (self.theme_.backdrop)
                self.drawOpaque(dc, ps.rcPaint);
            else {
                RECT r{};
                GetClientRect(wnd, &r);
                self.drawEmpty(dc, r);
            }
            EndPaint(wnd, &ps);
            return 0;
        }
        break;
    case WM_PRINTCLIENT:
        if (self.list_ && self.tasks_ && (self.theme_.backdrop || ListView_GetItemCount(wnd) == 0)) {
            RECT r{};
            GetClientRect(wnd, &r);
            HDC dc = reinterpret_cast<HDC>(wp);
            if (self.theme_.backdrop)
                self.drawOpaque(dc, r);
            else
                self.drawEmpty(dc, r);
            return 0;
        }
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        const int row = self.hitRow({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, true);
        if (row < 0) break;
        SetFocus(wnd);
        ListView_SetItemState(wnd, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        self.pressed_ = true;
        self.pressedId_ = (*self.tasks_)[row].id;
        SetCapture(wnd);
        ListView_RedrawItems(wnd, row, row);
        self.hideTip();
        return 0;
    }
    case WM_LBUTTONUP:
        if (self.pressed_) {
            const int row = self.hitRow({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, true);
            const bool commit = row >= 0 && (*self.tasks_)[row].id == self.pressedId_;
            self.pressed_ = false;
            if (GetCapture() == wnd) ReleaseCapture();
            InvalidateRect(wnd, nullptr, FALSE);
            if (commit) ListView_SetCheckState(wnd, row, !ListView_GetCheckState(wnd, row));
            return 0;
        }
        break;
    case WM_SETCURSOR: {
        POINT p{};
        if (LOWORD(lp) == HTCLIENT && GetCursorPos(&p) && ScreenToClient(wnd, &p) &&
            self.hitRow(p, true) >= 0) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    }
    case WM_CANCELMODE:
    case WM_CAPTURECHANGED:
        if (self.pressed_) {
            self.pressed_ = false;
            InvalidateRect(wnd, nullptr, FALSE);
        }
        break;
    case WM_MOUSEMOVE:
        self.updateTip({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        break;
    case WM_MOUSELEAVE:
    case WM_VSCROLL:
    case WM_HSCROLL:
    case WM_MOUSEWHEEL:
        self.hideTip();
        break;
    case WM_SIZE:
        self.hideTip();
        break;
    case WM_TIMER:
        if (wp == timerId) {
            self.advance();
            return 0;
        }
        break;
    case WM_DESTROY:
        self.release();
        RemoveWindowSubclass(wnd, subclass, id);
        break;
    }
    return DefSubclassProc(wnd, msg, wp, lp);
}
} // namespace glass
