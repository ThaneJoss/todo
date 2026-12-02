#define NOMINMAX
#include "glass_controls.h"
#include "widget_surface.h"

#include <objidl.h>
#include <commctrl.h>
#include <gdiplus.h>
#include <algorithm>
#include <memory>
#include <new>
#include <string>

namespace glass {
namespace {
using namespace Gdiplus;
constexpr UINT_PTR animationTimer = 0x4742;
constexpr ULONGLONG transitionMs = 115;

struct Transition {
    float from = 0, to = 0;
    ULONGLONG start = 0;

    float value(ULONGLONG now) const {
        float remaining = 1.f - std::min(1.f, static_cast<float>(now - start) / transitionMs);
        return to + (from - to) * remaining * remaining;
    }

    void target(float next, ULONGLONG now, bool animate) {
        if (!animate) {
            from = to = next;
        } else if (next != to) {
            from = value(now);
            to = next;
            start = now;
        }
    }

    bool moving(ULONGLONG now) const { return from != to && now - start < transitionMs; }
};

struct ButtonState {
    explicit ButtonState(ButtonKind value) : kind(value) {}
    ButtonKind kind;
    int mode = 0;
    SIZE clipped{};
    bool pointerInside = false, animate = false;
    Transition hover, press;
    std::unique_ptr<Font> labelFont;
};

COLORREF mix(COLORREF a, COLORREF b, float amount) {
    auto channel = [amount](int x, int y) { return static_cast<int>(x + (y - x) * amount + .5f); };
    return RGB(channel(GetRValue(a), GetRValue(b)), channel(GetGValue(a), GetGValue(b)),
               channel(GetBValue(a), GetBValue(b)));
}
Color color(COLORREF value, BYTE alpha = 255) {
    return Color(alpha, GetRValue(value), GetGValue(value), GetBValue(value));
}

void clipButton(HWND hwnd, ButtonState& state) {
    RECT r{};
    GetClientRect(hwnd, &r);
    int w = r.right, h = r.bottom, corner = std::min(w, h);
    if (corner <= 0 || (state.clipped.cx == w && state.clipped.cy == h)) return;
    HRGN region = CreateRoundRectRgn(0, 0, w + 1, h + 1, corner, corner);
    if (region) {
        state.clipped = {w, h}; // SetWindowRgn may synchronously send WM_WINDOWPOSCHANGED.
        if (!SetWindowRgn(hwnd, region, TRUE)) {
            state.clipped = {};
            DeleteObject(region);
        }
    }
}

void updateButton(HWND hwnd, ButtonState& state) {
    ULONGLONG now = GetTickCount64();
    bool enabled = IsWindowEnabled(hwnd) != FALSE;
    state.hover.target(enabled && state.pointerInside ? 1.f : 0.f, now, state.animate);
    state.press.target(enabled && (SendMessageW(hwnd, BM_GETSTATE, 0, 0) & BST_PUSHED) ? 1.f : 0.f, now,
                       state.animate);
    if (state.hover.moving(now) || state.press.moving(now)) SetTimer(hwnd, animationTimer, 16, nullptr);
    InvalidateRect(hwnd, nullptr, FALSE);
}

LRESULT CALLBACK buttonProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& state = *reinterpret_cast<ButtonState*>(data);
    switch (msg) {
    case WM_NCDESTROY:
        KillTimer(hwnd, animationTimer);
        RemoveWindowSubclass(hwnd, buttonProc, id);
        delete &state;
        return DefSubclassProc(hwnd, msg, wp, lp);
    case WM_SIZE:
        clipButton(hwnd, state);
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE:
        if (!state.pointerInside) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            state.pointerInside = TrackMouseEvent(&track) != FALSE;
            updateButton(hwnd, state);
        }
        break;
    case WM_MOUSELEAVE:
        state.pointerInside = false;
        updateButton(hwnd, state);
        break;
    case WM_TIMER:
        if (wp == animationTimer) {
            const auto now = GetTickCount64();
            if (!state.hover.moving(now) && !state.press.moving(now)) KillTimer(hwnd, animationTimer);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN || (state.kind == ButtonKind::Mode && (wp == VK_DOWN || wp == VK_F4))) {
            if (!(lp & (1L << 30))) SendMessageW(hwnd, BM_CLICK, 0, 0);
            return 0;
        }
        break;
    case BM_SETSTATE:
    case WM_ENABLE:
    case WM_CAPTURECHANGED: {
        auto result = DefSubclassProc(hwnd, msg, wp, lp);
        // The button's native handler can notify the owner and destroy the control.
        DWORD_PTR current = 0;
        if (GetWindowSubclass(hwnd, buttonProc, id, &current))
            updateButton(hwnd, *reinterpret_cast<ButtonState*>(current));
        return result;
    }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

struct EntryHint {
    WidgetSurface& surface;
    std::wstring text;
    bool composing = false;
};

void paintEntryHint(HWND edit, HDC dc, const EntryHint& hint) {
    const auto& colors = hint.surface.colors;
    RECT bounds{};
    GetClientRect(edit, &bounds);
    int old = SaveDC(dc);
    SetDCBrushColor(dc, colors.field);
    FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    SendMessageW(edit, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&bounds));
    // Leave clearance for the system caret at the insertion point.
    bounds.left += std::max(1, MulDiv(2, hint.surface.dpi, 96));
    auto font = reinterpret_cast<HFONT>(SendMessageW(edit, WM_GETFONT, 0, 0));
    SelectObject(dc, font ? static_cast<HGDIOBJ>(font) : GetStockObject(DEFAULT_GUI_FONT));
    SetTextColor(dc, colors.highContrast ? GetSysColor(COLOR_WINDOWTEXT) : colors.muted);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, hint.text.c_str(), -1, &bounds, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    RestoreDC(dc, old);
}

LRESULT CALLBACK entryProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& hint = *reinterpret_cast<EntryHint*>(data);
    switch (msg) {
    case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, entryProc, id);
        delete &hint;
        return DefSubclassProc(hwnd, msg, wp, lp);
    case WM_PAINT:
    case WM_PRINTCLIENT:
        if (!hint.composing && GetWindowTextLengthW(hwnd) == 0) {
            if (wp) {
                paintEntryHint(hwnd, reinterpret_cast<HDC>(wp), hint);
            } else if (msg == WM_PAINT) {
                PAINTSTRUCT paint{};
                HDC dc = BeginPaint(hwnd, &paint);
                paintEntryHint(hwnd, dc, hint);
                EndPaint(hwnd, &paint);
            }
            return 0;
        }
        break;
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_ENDCOMPOSITION:
    case WM_KILLFOCUS:
    case WM_SETFOCUS:
        hint.composing = msg == WM_IME_STARTCOMPOSITION;
        InvalidateRect(hwnd, nullptr, TRUE);
        break;
    case WM_CHAR:
    case WM_KEYDOWN:
    case WM_SETTEXT:
    case WM_IME_COMPOSITION:
    case WM_IME_CHAR:
    case EM_REPLACESEL:
    case WM_PASTE:
    case WM_CLEAR:
    case WM_CUT:
    case WM_UNDO:
    case EM_UNDO: {
        const bool wasEmpty = GetWindowTextLengthW(hwnd) == 0;
        LRESULT result = DefSubclassProc(hwnd, msg, wp, lp);
        if (IsWindow(hwnd) && wasEmpty != (GetWindowTextLengthW(hwnd) == 0))
            InvalidateRect(hwnd, nullptr, TRUE);
        return result;
    }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

ButtonState* getState(HWND hwnd) {
    DWORD_PTR data = 0;
    return GetWindowSubclass(hwnd, buttonProc, 1, &data) ? reinterpret_cast<ButtonState*>(data) : nullptr;
}

void pill(GraphicsPath& path, float x, float y, float w, float h) {
    const float d = std::min(w, h);
    path.AddArc(x, y, d, h, 90, 180);
    path.AddArc(x + w - d, y, d, h, 270, 180);
    path.CloseFigure();
}

void stroke(Graphics& g, Pen& pen, float x1, float y1, float x2, float y2) { g.DrawLine(&pen, x1, y1, x2, y2); }

void render(Graphics& g, int w, int h, float scale, const Theme& t, const ButtonState& s, UINT flags) {
    const bool strong = s.kind == ButtonKind::Add;
    const bool disabled = (flags & ODS_DISABLED) != 0;
    const bool selected = (flags & ODS_SELECTED) != 0;
    const auto now = GetTickCount64();
    const float over = s.hover.value(now);
    const float down = s.animate ? s.press.value(now) : (selected ? 1.f : 0.f);
    const float width = w / scale, height = h / scale;
    const COLORREF white = RGB(255, 255, 255);
    COLORREF top, bottom, edge, ink;
    if (t.highContrast) {
        const bool highlight = !disabled && (strong || over > .5f || selected);
        top = bottom = GetSysColor(highlight ? COLOR_HIGHLIGHT : COLOR_BTNFACE);
        ink = GetSysColor(disabled ? COLOR_GRAYTEXT : highlight ? COLOR_HIGHLIGHTTEXT : COLOR_BTNTEXT);
        edge = GetSysColor(COLOR_BTNTEXT);
    } else if (strong) {
        const COLORREF base = t.dark ? RGB(78, 96, 181) : t.accent;
        top = mix(base, white, .06f + .10f * over);
        bottom = mix(base, RGB(58, 44, 156), .32f + .27f * down);
        edge = mix(base, white, .15f);
        ink = white;
    } else {
        top = mix(t.field, white, t.dark ? .05f + .08f * over : .73f);
        bottom = mix(t.field, t.selected, .15f + .48f * over + .30f * down);
        edge = mix(t.edge, t.accent, .14f + .30f * over);
        ink = t.ink;
    }
    if (disabled && !t.highContrast) {
        top = bottom = t.field;
        edge = t.edge;
        ink = t.muted;
    }
    {
        g.SetPageUnit(UnitPixel);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
        g.ScaleTransform(scale, scale);
        GraphicsPath shape;
        constexpr float inset = 1.5f;
        pill(shape, inset, inset, width - 2.f * inset, height - 2.f * inset);
        const bool opaque = strong || t.highContrast;
        LinearGradientBrush fill(PointF(0.f, 0.f), PointF(0.f, height), color(top, opaque ? 255 : 223),
                                 color(bottom, opaque ? 255 : 201));
        g.FillPath(&fill, &shape);
        Pen border(color(edge, t.highContrast ? 255 : 202), t.highContrast ? 1.5f : .95f);
        g.DrawPath(&border, &shape);
        if ((flags & ODS_FOCUS) && !(flags & ODS_NOFOCUSRECT) && height >= 13.f) {
            GraphicsPath focus;
            pill(focus, 3.f, 3.f, width - 6.f, height - 6.f);
            Pen ring(color(t.highContrast ? ink : strong ? white : t.accent), 1.45f);
            g.DrawPath(&ring, &focus);
        }

        const float cy = height * .5f + down * .7f;
        const float cx = width * .5f;
        Pen pen(color(ink), strong ? 2.15f : 1.5f);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        pen.SetLineJoin(LineJoinRound);
        if (s.kind == ButtonKind::Add) {
            stroke(g, pen, cx, cy + 6.f, cx, cy - 6.f);
            PointF points[]{{cx - 5.f, cy - 1.f}, {cx, cy - 6.f}, {cx + 5.f, cy - 1.f}};
            g.DrawLines(&pen, points, 3);
        } else if (s.kind == ButtonKind::Close) {
            stroke(g, pen, cx - 4.f, cy - 4.f, cx + 4.f, cy + 4.f);
            stroke(g, pen, cx + 4.f, cy - 4.f, cx - 4.f, cy + 4.f);
        } else if (s.kind == ButtonKind::Mode) {
            g.DrawRectangle(&pen, 12.f, cy - 3.f, 9.f, 7.f);
            PointF back[]{{15.f, cy - 6.f}, {24.f, cy - 6.f}, {24.f, cy + 1.f}};
            g.DrawLines(&pen, back, 3);
            PointF chevron[]{{width - 18.f, cy - 1.5f}, {width - 14.5f, cy + 2.f}, {width - 11.f, cy - 1.5f}};
            g.DrawLines(&pen, chevron, 3);
        } else if (s.kind == ButtonKind::Remove) {
            const float x = width >= 66.f ? 17.f : cx;
            stroke(g, pen, x - 6.f, cy - 3.5f, x + 6.f, cy - 3.5f);
            stroke(g, pen, x - 2.f, cy - 6.f, x + 2.f, cy - 6.f);
            PointF bin[]{{x - 4.f, cy - .8f}, {x - 3.5f, cy + 5.f}, {x + 3.5f, cy + 5.f}, {x + 4.f, cy - .8f}};
            g.DrawLines(&pen, bin, 4);
        }
    }
    const wchar_t* label = nullptr;
    float left = 0.f, right = width;
    if (s.kind == ButtonKind::Mode) {
        label = modeLabel(s.mode);
        left = 27.f;
        right -= 20.f;
    } else if (s.kind == ButtonKind::Remove && width >= 66.f) {
        label = L"删除";
        left = 29.f;
        right -= 7.f;
    } else if (s.kind == ButtonKind::Undo) {
        label = L"撤销";
    }
    if (label && s.labelFont) {
        StringFormat format(StringFormat::GenericTypographic());
        format.SetFormatFlags(StringFormatFlagsNoWrap);
        format.SetAlignment(StringAlignmentCenter);
        format.SetLineAlignment(StringAlignmentCenter);
        SolidBrush text(color(ink));
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        g.DrawString(label, -1, s.labelFont.get(), RectF(left, down * .7f, right - left, height), &format,
                     &text);
    }
}
} // namespace

bool attachButton(HWND button, ButtonKind kind) {
    if (!button) return false;
    if (auto* existing = getState(button)) return existing->kind == kind;
    auto* state = new (std::nothrow) ButtonState{kind};
    if (!state) return false;
    if (!SetWindowSubclass(button, buttonProc, 1, reinterpret_cast<DWORD_PTR>(state))) {
        delete state;
        return false;
    }
    if (kind == ButtonKind::Mode || kind == ButtonKind::Remove || kind == ButtonKind::Undo) {
        FontFamily yahei(L"Microsoft YaHei UI"), noto(L"Noto Sans CJK SC");
        const auto* family = yahei.GetLastStatus() == Ok  ? &yahei
                             : noto.GetLastStatus() == Ok ? &noto
                                                          : FontFamily::GenericSansSerif();
        state->labelFont = std::make_unique<Font>(family, 13.f, FontStyleRegular, UnitPixel);
    }
    clipButton(button, *state);
    if (kind == ButtonKind::Mode) setModeLabel(button, 0);
    return true;
}

bool attachEntryHint(HWND edit, WidgetSurface& surface, const wchar_t* hint) {
    if (!edit || !hint) return false;
    auto* state = new (std::nothrow) EntryHint{surface, hint};
    if (!state) return false;
    if (!SetWindowSubclass(edit, entryProc, 1, reinterpret_cast<DWORD_PTR>(state))) {
        delete state;
        return false;
    }
    // Expose the cue to native accessibility clients; its focused rendering is ours.
    SendMessageW(edit, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(hint));
    return true;
}

bool drawButton(const DRAWITEMSTRUCT& item, WidgetSurface& surface, bool animate) {
    if (item.CtlType != ODT_BUTTON) return false;
    auto* state = getState(item.hwndItem);
    if (!state) return false;
    const int w = item.rcItem.right - item.rcItem.left;
    const int h = item.rcItem.bottom - item.rcItem.top;
    if (w < 4 || h < 4) return true;
    state->animate = animate && !surface.colors.highContrast;
    const auto now = GetTickCount64();
    const float pressed = (item.itemState & ODS_SELECTED) ? 1.f : 0.f;
    if (!state->animate) {
        state->hover.target(state->pointerInside ? 1.f : 0.f, now, false);
        state->press.target(pressed, now, false);
        KillTimer(item.hwndItem, animationTimer);
    } else if (pressed != state->press.to) {
        state->press.target(pressed, now, true);
        SetTimer(item.hwndItem, animationTimer, 16, nullptr);
    }
    // Copy the parent pixels before drawing, including their alpha on a DWM backdrop.
    HWND parent = GetParent(item.hwndItem);
    RECT bounds{}, source = item.rcItem;
    GetClientRect(parent, &bounds);
    MapWindowPoints(item.hwndItem, parent, reinterpret_cast<POINT*>(&source), 2);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = w;
    info.bmiHeader.biHeight = -h;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* pixels = nullptr;
    HDC mem = CreateCompatibleDC(item.hDC);
    HBITMAP bitmap = CreateDIBSection(item.hDC, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    const float scale = std::max(1, surface.dpi) / 96.f;
    if (mem && bitmap && pixels) {
        auto prior = SelectObject(mem, bitmap);
        surface.blit(mem, bounds.right, bounds.bottom, source, {0, 0});
        GdiFlush();
        {
            Bitmap tile(w, h, w * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(pixels));
            Graphics graphics(&tile);
            render(graphics, w, h, scale, surface.colors, *state, item.itemState);
        }
        BitBlt(item.hDC, item.rcItem.left, item.rcItem.top, w, h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, prior);
    } else {
        surface.blit(item.hDC, bounds.right, bounds.bottom, source, {item.rcItem.left, item.rcItem.top});
        Graphics graphics(item.hDC);
        graphics.TranslateTransform(static_cast<float>(item.rcItem.left), static_cast<float>(item.rcItem.top));
        render(graphics, w, h, scale, surface.colors, *state, item.itemState);
    }
    if (bitmap) DeleteObject(bitmap);
    if (mem) DeleteDC(mem);
    return true;
}

const wchar_t* modeLabel(int mode) {
    if (mode == 1) return L"嵌入桌面";
    if (mode == 2) return L"置顶";
    return L"普通窗口";
}

void setModeLabel(HWND button, int mode) {
    auto* state = getState(button);
    if (!state || state->kind != ButtonKind::Mode) return;
    state->mode = mode;
    std::wstring name = L"窗口模式：";
    name += modeLabel(mode);
    SetWindowTextW(button, name.c_str());
    InvalidateRect(button, nullptr, FALSE);
}

int chooseMode(HWND button, int mode) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return -1;
    for (int i = 0; i < 3; ++i) AppendMenuW(menu, MF_STRING, i + 1, modeLabel(i));
    CheckMenuRadioItem(menu, 1, 3, mode + 1, MF_BYCOMMAND);
    RECT anchor{};
    GetWindowRect(button, &anchor);
    TPMPARAMS placement{sizeof(placement), anchor};
    const int selected =
        TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON,
                         anchor.right, anchor.bottom, GetParent(button), &placement);
    DestroyMenu(menu);
    return selected ? selected - 1 : -1;
}
} // namespace glass
