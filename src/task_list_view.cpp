#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "task_list_view.h"
#include "glass_text.h"
#include "task_store.h"
#include "widget_surface.h"
#include <algorithm>
#include <cmath>
#include <gdiplus.h>
#include <objidl.h>
#include <windowsx.h>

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
void drawIcon(Graphics& destination, int x, int y, int width, int height, std::vector<DWORD>& output,
              Paint paint) {
    if (width <= 0 || height <= 0) return;
    if (output.empty()) {
        constexpr int samples = 4;
        const int sw = width * samples, sh = height * samples;
        std::vector<DWORD> high(static_cast<size_t>(sw) * sh);
        {
            Bitmap bitmap(sw, sh, sw * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE*>(high.data()));
            Graphics g(&bitmap);
            g.Clear(Color(0, 0, 0, 0));
            g.SetPageUnit(UnitPixel);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.ScaleTransform(samples, samples);
            paint(g);
            g.Flush(FlushIntentionSync);
        }
        output.resize(static_cast<size_t>(width) * height);
        for (int dy = 0; dy < height; ++dy) {
            for (int dx = 0; dx < width; ++dx) {
                unsigned alpha = 0, r = 0, green = 0, b = 0;
                for (int iy = 0; iy < samples; ++iy) {
                    const auto* row = high.data() + (dy * samples + iy) * sw + dx * samples;
                    for (int ix = 0; ix < samples; ++ix) {
                        alpha += row[ix] >> 24;
                        r += (row[ix] >> 16) & 255;
                        green += (row[ix] >> 8) & 255;
                        b += row[ix] & 255;
                    }
                }
                output[dy * width + dx] = (((alpha + 8) / 16) << 24) | (((r + 8) / 16) << 16) |
                                          (((green + 8) / 16) << 8) | ((b + 8) / 16);
            }
        }
    }
    Bitmap icon(width, height, width * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE*>(output.data()));
    destination.DrawImage(&icon, x, y, width, height);
}

void configureText(StringFormat& format, bool centered) {
    format.SetFormatFlags(StringFormatFlagsNoWrap);
    format.SetAlignment(centered ? StringAlignmentCenter : StringAlignmentNear);
    format.SetLineAlignment(StringAlignmentCenter);
    format.SetTrimming(StringTrimmingEllipsisCharacter);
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

bool TaskListView::attach(HWND list, const std::vector<Task>& tasks, WidgetSurface& surface) {
    if (list_ || !list ||
        !SetWindowSubclass(list, subclass, reinterpret_cast<UINT_PTR>(this), reinterpret_cast<DWORD_PTR>(this)))
        return false;
    list_ = list;
    tasks_ = &tasks;
    surface_ = &surface;
    project(false);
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
    for (auto& pixels : chevronPixels_) pixels.clear();
    emptyPixels_.clear();
    dpi = std::max(1, dpi);
    if (!font_ || font != sourceFont_ || dpi != dpi_) {
        LOGFONTW body{};
        const HFONT source = font ? font : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        if (GetObjectW(source, sizeof(body), &body)) {
            body.lfHeight = -std::max<int>(std::abs(body.lfHeight), MulDiv(17, dpi, 96));
            body.lfWeight = std::max<LONG>(body.lfWeight, FW_SEMIBOLD);
            if (HFONT next = CreateFontIndirectW(&body)) {
                SendMessageW(list_, WM_SETFONT, reinterpret_cast<WPARAM>(next), FALSE);
                if (font_) DeleteObject(font_);
                font_ = next;
                sourceFont_ = font;
            }
        }
    }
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

void TaskListView::project(bool expanded) {
    expanded_ = expanded;
    visible_.clear();
    heading_ = -1;
    if (!tasks_) return;
    const int count = static_cast<int>(tasks_->size());
    for (int i = 0; i < count; ++i)
        if (!(*tasks_)[i].done) visible_.push_back(i);
    if (rowCount() == count) return;
    heading_ = rowCount();
    visible_.push_back(-1);
    if (expanded_) {
        for (int i = 0; i < count; ++i)
            if ((*tasks_)[i].done) visible_.push_back(i);
    }
}

int TaskListView::taskIndex(int row) const {
    return row >= 0 && row < rowCount() ? visible_[row] : -1;
}

int TaskListView::rowForTask(int index) const {
    if (index < 0) return -1;
    const auto it = std::find(visible_.begin(), visible_.end(), index);
    return it == visible_.end() ? -1 : static_cast<int>(it - visible_.begin());
}

void TaskListView::completionChanged(int row, bool done) {
    const int index = taskIndex(row);
    if (!list_ || index < 0) return;
    const auto id = (*tasks_)[index].id;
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
    if (font_) {
        if (reinterpret_cast<HFONT>(SendMessageW(list_, WM_GETFONT, 0, 0)) == font_)
            SendMessageW(list_, WM_SETFONT, reinterpret_cast<WPARAM>(sourceFont_), FALSE);
        DeleteObject(font_);
        font_ = nullptr;
    }
    list_ = nullptr;
}
int TaskListView::hitRow(POINT p, bool checkOnly) const {
    RECT client{}, band{};
    GetClientRect(list_, &client);
    if (!PtInRect(&client, p) || !rowCount()) return -1;
    const int top = ListView_GetTopIndex(list_);
    if (top < 0 || !ListView_GetItemRect(list_, top, &band, LVIR_BOUNDS) || band.bottom <= band.top ||
        p.y < band.top)
        return -1;
    // Report view uses one row height. Include the blank area after the native
    // label so the entire disclosure row responds to a click.
    const int row = top + (p.y - band.top) / (band.bottom - band.top);
    if (row >= rowCount() || (checkOnly && row != heading_ && p.x >= px(44))) return -1;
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
    const int index = taskIndex(row);
    if (index < 0) return;
    RECT r{}, client{};
    if (!ListView_GetItemRect(list_, row, &r, LVIR_BOUNDS)) return;
    GetClientRect(list_, &client);
    r.left = px(46);
    r.right = client.right - px(14);
    const auto& title = (*tasks_)[index].title;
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

void TaskListView::drawRow(Graphics& g, const Font& font, int row, int width, int height) {
    if (row < 0 || row >= rowCount()) return;
    const RECT r{0, 0, width, height};
    const UINT state = ListView_GetItemState(list_, row, LVIS_SELECTED | LVIS_FOCUSED);
    const bool selected = (state & LVIS_SELECTED) != 0;
    const bool focus = (state & LVIS_FOCUSED) && GetFocus() == list_ &&
                       !(SendMessageW(list_, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const COLORREF selection = theme_.highContrast ? GetSysColor(COLOR_HIGHLIGHT) : theme_.selected;
    const COLORREF ink = selected && theme_.highContrast ? GetSysColor(COLOR_HIGHLIGHTTEXT) : theme_.ink;
    const COLORREF muted = selected && theme_.highContrast ? ink : theme_.muted;
    const COLORREF accent = selected && theme_.highContrast ? ink : theme_.accent;
    const float scale = dpi_ / 96.f;
    {
        if (selected) {
            SolidBrush fill(tone(selection, theme_.highContrast ? 255 : (theme_.dark ? 142 : 116)));
            roundBox(g,
                     RectF(static_cast<float>(px(3)), static_cast<float>(r.top + px(2)),
                           static_cast<float>(r.right - px(6)), static_cast<float>(r.bottom - r.top - px(4))),
                     9 * scale, &fill);
        } else if (row + 1 < rowCount()) {
            Pen separator(tone(theme_.edge, theme_.highContrast ? 255 : 130), std::max(1.f, scale * .7f));
            g.DrawLine(&separator, static_cast<float>(px(46)), r.bottom - .5f,
                       static_cast<float>(r.right - px(12)), r.bottom - .5f);
        }
    }
    const int index = taskIndex(row);
    const wchar_t* title = L"已完成";
    int length = -1;
    COLORREF titleInk = ink;
    if (index < 0) {
        drawChevron(g, height, selected, accent);
    } else {
        const Task& task = (*tasks_)[index];
        const float amount = drawCheck(g, task, height, selected, muted, accent);
        // The filled check leaves short titles and Chinese strokes intact.
        titleInk = blend(ink, muted, .16f * amount).ToCOLORREF();
        title = task.title.data();
        length = static_cast<int>(task.title.size());
    }
    const RectF text(static_cast<REAL>(px(46)), 0.f, static_cast<REAL>(std::max(0, width - px(60))),
                     static_cast<REAL>(height));
    const auto saved = g.Save();
    g.SetClip(text, CombineModeIntersect);
    StringFormat format(StringFormat::GenericTypographic());
    configureText(format, false);
    drawText(g, title, length, font, text, format, titleInk);
    g.Restore(saved);
    if (focus) {
        Pen edge(tone(theme_.highContrast ? ink : theme_.accent, theme_.highContrast ? 255 : 220),
                 scale * 1.3f);
        if (theme_.highContrast) edge.SetDashStyle(DashStyleDot);
        roundBox(g,
                 RectF(static_cast<float>(px(5)), static_cast<float>(px(3)),
                       static_cast<float>(width - 2 * px(5)), static_cast<float>(height - 2 * px(3))),
                 8 * scale, nullptr, &edge);
    }
}

float TaskListView::drawCheck(Graphics& g, const Task& task, int height, bool selected, COLORREF muted,
                              COLORREF accent) {
    float amount = task.done ? 1.f : 0.f;
    auto current = std::find_if(transitions_.begin(), transitions_.end(),
                                [&](const Transition& t) { return t.id == task.id; });
    if (current != transitions_.end()) amount = current->value(GetTickCount64());

    const float scale = dpi_ / 96.f;
    const float radius = 9 * scale;
    const COLORREF base =
        selected ? (theme_.highContrast ? GetSysColor(COLOR_HIGHLIGHT) : theme_.selected) : theme_.panel;
    const bool pressed = pressed_ && !pressedHeading_ && pressedId_ == task.id && !theme_.highContrast;
    const int extent = px(13) + 1;
    const int key = (selected ? 1 : 0) + (pressed ? 2 : 0) + (amount == 1.f ? 4 : 0);
    std::vector<DWORD> animated;
    auto& pixels = (amount == 0.f || amount == 1.f) ? checkPixels_[key] : animated;
    drawIcon(g, px(24) - extent, height / 2 - extent, 2 * extent, 2 * extent, pixels,
             [&](Graphics& g) {
                 const float c = static_cast<float>(extent);
                 if (pressed) {
                     const float outer = radius + 3 * scale;
                     SolidBrush halo(tone(accent, 42));
                     g.FillEllipse(&halo, c - outer, c - outer, 2 * outer, 2 * outer);
                 }
                 SolidBrush fill(tone(accent, static_cast<BYTE>(255.f * amount)));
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

    return amount;
}

void TaskListView::drawChevron(Graphics& g, int height, bool selected, COLORREF ink) {
    const int extent = px(10) + 1;
    auto& pixels = chevronPixels_[(selected ? 1 : 0) + (expanded_ ? 2 : 0)];
    drawIcon(g, px(24) - extent, height / 2 - extent, 2 * extent, 2 * extent, pixels, [&](Graphics& icon) {
        icon.TranslateTransform(static_cast<float>(extent), static_cast<float>(extent));
        icon.ScaleTransform(dpi_ / 96.f, dpi_ / 96.f);
        if (expanded_) icon.RotateTransform(90.f);
        Pen line(tone(ink), 2.25f);
        line.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        line.SetLineJoin(LineJoinRound);
        const PointF arrow[] = {{-2.4f, -5.f}, {2.6f, 0.f}, {-2.4f, 5.f}};
        icon.DrawLines(&line, arrow, 3);
    });
}

void TaskListView::drawEmpty(Graphics& g, const Font& font, int width, int height) {
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    const float s = dpi_ / 96.f;
    const bool withIcon = h >= 100 * s;
    const float cx = w * .5f, cy = h * .5f - (withIcon ? 15 * s : 0.f);
    if (withIcon) {
        const int halfWidth = px(36) + 1, halfHeight = px(28) + 1;
        drawIcon(g, static_cast<int>(cx) - halfWidth, static_cast<int>(cy) - halfHeight, 2 * halfWidth,
                 2 * halfHeight, emptyPixels_, [&](Graphics& g) {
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
    StringFormat format(StringFormat::GenericTypographic());
    configureText(format, true);
    const RectF bounds(0.f, withIcon ? cy + 23 * s : 0.f, w, withIcon ? 29 * s : h);
    const COLORREF labelInk = blend(theme_.ink, theme_.muted, .40f).ToCOLORREF();
    drawText(g, L"暂无待办", -1, font, bounds, format, labelInk);
}

void TaskListView::paint(HDC dc, const RECT& requested) {
    RECT client{}, clip{};
    GetClientRect(list_, &client);
    if (!dc || !surface_ || !IntersectRect(&clip, &client, &requested)) return;
    // Transfer the same premultiplied glass pixels used by the parent instead of
    // flattening the interior of the list into a separate opaque rectangle.
    const auto sample = [&](HDC target, RECT area, POINT origin) {
        if (surface_->sample(list_, target, area, origin)) return;
        BITMAPINFO solid{};
        solid.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        solid.bmiHeader.biWidth = solid.bmiHeader.biHeight = 1;
        solid.bmiHeader.biPlanes = 1;
        solid.bmiHeader.biBitCount = 32;
        const DWORD pixel = tone(theme_.panel).GetValue();
        StretchDIBits(target, origin.x, origin.y, area.right - area.left, area.bottom - area.top, 0, 0, 1, 1,
                      &pixel, &solid, DIB_RGB_COLORS, SRCCOPY);
    };
    sample(dc, clip, {clip.left, clip.top});
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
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
        Font font(dc, font_ ? font_ : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT)));
        while (band.top < clip.bottom) {
            if (band.bottom > clip.top) {
                const RECT source{clip.left, std::max(clip.top, band.top), clip.right,
                                  std::min(clip.bottom, band.bottom)};
                const POINT local{source.left, source.top - band.top};
                sample(mem, source, local);
                GdiFlush();
                {
                    Bitmap image(width, height, width * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(bits));
                    Graphics renderer(&image);
                    renderer.SetPageUnit(UnitPixel);
                    renderer.SetSmoothingMode(SmoothingModeAntiAlias);
                    renderer.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
                    if (count)
                        drawRow(renderer, font, row, width, height);
                    else
                        drawEmpty(renderer, font, width, height);
                    renderer.Flush(FlushIntentionSync);
                }
                BitBlt(dc, source.left, source.top, source.right - source.left, source.bottom - source.top, mem,
                       local.x, local.y, SRCCOPY);
            }
            if (!count || ++row >= count || !ListView_GetItemRect(list_, row, &band, LVIR_BOUNDS)) break;
        }
        SelectObject(mem, previous);
    }
    if (dib) DeleteObject(dib);
    if (mem) DeleteDC(mem);
}

bool TaskListView::onNotify(const NMHDR* notification, LRESULT& result) {
    if (!list_ || !notification || notification->hwndFrom != list_) return false;
    if (heading_ >= 0 && notification->code == LVN_ITEMACTIVATE &&
        reinterpret_cast<const NMITEMACTIVATE*>(notification)->iItem == heading_) {
        // The parent rebuilds the item collection. Finish native activation first.
        PostMessageW(GetParent(list_), ToggleCompleted, 0, 0);
        result = 0;
        return true;
    }
    if (heading_ >= 0 && notification->code == LVN_ITEMCHANGING) {
        const auto& change = *reinterpret_cast<const NMLISTVIEW*>(notification);
        // This native item is a disclosure, not an editable checkbox.
        if (change.iItem == heading_ && (change.uChanged & LVIF_STATE) &&
            ((change.uOldState ^ change.uNewState) & LVIS_STATEIMAGEMASK) &&
            (change.uNewState & LVIS_STATEIMAGEMASK)) {
            result = TRUE;
            return true;
        }
    }
    if (notification->code != NM_CUSTOMDRAW) return false;
    auto* cd = reinterpret_cast<const NMLVCUSTOMDRAW*>(notification);
    if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) {
        RECT r{};
        GetClientRect(list_, &r);
        paint(cd->nmcd.hdc, r);
        result = CDRF_SKIPDEFAULT;
        return true;
    }
    return false;
}

LRESULT CALLBACK TaskListView::subclass(HWND wnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& self = *reinterpret_cast<TaskListView*>(data);
    switch (msg) {
    case WM_PAINT:
        if (self.surface_) {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(wnd, &ps);
            self.paint(dc, ps.rcPaint);
            EndPaint(wnd, &ps);
            return 0;
        }
        break;
    case WM_PRINTCLIENT:
        if (self.surface_) {
            RECT r{};
            GetClientRect(wnd, &r);
            self.paint(reinterpret_cast<HDC>(wp), r);
            return 0;
        }
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        self.discardActionUp_ = false;
        // The first release may move the task, remove the entire row, or
        // reveal a heading at its old coordinates. Consume the second click
        // before hit-testing the new layout. Use the input timestamp so slow
        // SQLite writes do not change Windows' double-click semantics.
        if (msg == WM_LBUTTONDBLCLK && self.lastClickWasAction_ &&
            static_cast<DWORD>(GetMessageTime()) - self.lastActionReleaseTime_ <= GetDoubleClickTime()) {
            self.lastClickWasAction_ = false;
            self.discardActionUp_ = true;
            return 0;
        }
        self.lastClickWasAction_ = false;
        const int row = self.hitRow({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, true);
        if (row < 0) break;
        SetFocus(wnd);
        ListView_SetItemState(wnd, row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        self.pressed_ = true;
        const int index = self.taskIndex(row);
        self.pressedHeading_ = row == self.heading_;
        if (index >= 0) self.pressedId_ = (*self.tasks_)[index].id;
        SetCapture(wnd);
        ListView_RedrawItems(wnd, row, row);
        self.hideTip();
        return 0;
    }
    case WM_LBUTTONUP:
        if (self.discardActionUp_) {
            self.discardActionUp_ = false;
            return 0;
        }
        if (self.pressed_) {
            const int row = self.hitRow({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, true);
            const int index = self.taskIndex(row);
            const bool toggleHeading = self.pressedHeading_ && row >= 0 && row == self.heading_;
            const bool toggleTask =
                !self.pressedHeading_ && index >= 0 && (*self.tasks_)[index].id == self.pressedId_;
            self.pressed_ = false;
            if (GetCapture() == wnd) ReleaseCapture();
            InvalidateRect(wnd, nullptr, FALSE);
            if (toggleHeading || toggleTask) {
                self.lastClickWasAction_ = true;
                self.lastActionReleaseTime_ = static_cast<DWORD>(GetMessageTime());
            }
            if (toggleHeading) SendMessageW(GetParent(wnd), ToggleCompleted, 0, 0);
            if (toggleTask) ListView_SetCheckState(wnd, row, !ListView_GetCheckState(wnd, row));
            return 0;
        }
        break;
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_CHAR:
        if (self.heading_ >= 0 && ListView_GetNextItem(wnd, -1, LVNI_FOCUSED) == self.heading_) {
            const bool toggle = wp == VK_SPACE || wp == VK_RETURN;
            const bool arrow = msg != WM_CHAR && (wp == VK_LEFT || wp == VK_RIGHT);
            if (toggle || arrow) {
                if (msg == WM_KEYDOWN && !(lp & (1L << 30)) && (toggle || ((wp == VK_RIGHT) != self.expanded_)))
                    SendMessageW(GetParent(wnd), ToggleCompleted, 0, 0);
                return 0;
            }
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
