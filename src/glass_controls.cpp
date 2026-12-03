#define NOMINMAX
#include "glass_controls.h"
#include "glass_text.h"
#include <vector>
#include "widget_surface.h"

#include <objidl.h>
#include <commctrl.h>
#include <gdiplus.h>
#include <algorithm>
#include <cstdlib>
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

class RenderTile {
public:
    HDC dc{};
    DWORD* pixels{};

    RenderTile() = default;
    RenderTile(const RenderTile&) = delete;
    RenderTile& operator=(const RenderTile&) = delete;
    ~RenderTile() { release(); }

    bool ensure(HDC compatible, int w, int h) {
        if (dc && size_.cx == w && size_.cy == h) return true;
        release();
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = w;
        info.bmiHeader.biHeight = -h;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        dc = CreateCompatibleDC(compatible);
        bitmap_ = CreateDIBSection(compatible, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dc || !bitmap_ || !bits) {
            release();
            return false;
        }
        previous_ = SelectObject(dc, bitmap_);
        pixels = static_cast<DWORD*>(bits);
        size_ = {w, h};
        return true;
    }

private:
    SIZE size_{};
    HBITMAP bitmap_{};
    HGDIOBJ previous_{};
    void release() {
        if (dc && previous_) SelectObject(dc, previous_);
        if (bitmap_) DeleteObject(bitmap_);
        if (dc) DeleteDC(dc);
        previous_ = nullptr;
        bitmap_ = nullptr;
        pixels = nullptr;
        dc = nullptr;
    }
};

struct ButtonState {
    explicit ButtonState(ButtonKind value) : kind(value) {}
    ButtonKind kind;
    int mode = 0;
    SIZE clipped{};
    bool pointerInside = false, animate = false;
    Transition hover, press;
    RenderTile buffer;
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

void invalidateControl(HWND hwnd) {
    InvalidateRect(hwnd, nullptr, FALSE);
    RECT r{};
    GetClientRect(hwnd, &r);
    HWND parent = GetParent(hwnd);
    if (parent) {
        MapWindowPoints(hwnd, parent, reinterpret_cast<POINT*>(&r), 2);
        InvalidateRect(parent, &r, FALSE);
    }
}

void updateButton(HWND hwnd, ButtonState& state) {
    ULONGLONG now = GetTickCount64();
    bool enabled = IsWindowEnabled(hwnd) != FALSE;
    state.hover.target(enabled && state.pointerInside ? 1.f : 0.f, now, state.animate);
    state.press.target(enabled && (SendMessageW(hwnd, BM_GETSTATE, 0, 0) & BST_PUSHED) ? 1.f : 0.f, now,
                       state.animate);
    if (state.hover.moving(now) || state.press.moving(now)) SetTimer(hwnd, animationTimer, 16, nullptr);
    invalidateControl(hwnd);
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
            invalidateControl(hwnd);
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

enum class Matte { None, Black, White };

struct EntryHint {
    EntryHint(WidgetSurface& host, const wchar_t* value) : surface(host), text(value) {}
    WidgetSurface& surface;
    std::wstring text;
    bool composing = false;
    Matte matte = Matte::None;
    RenderTile surfaceTile, black, white;
    std::unique_ptr<Font> font;
    std::vector<BYTE> coverage;
};

void compositeNativeInk(EntryHint& state, int width, int height) {
    auto* background = state.surfaceTile.pixels;
    auto* black = state.black.pixels;
    auto* white = state.white.pixels;
    const size_t count = size_t(width) * height;
    state.coverage.resize(count);
    for (size_t i = 0; i < count; ++i) {
        const DWORD b = black[i], w = white[i];
        // ClearType samples each channel independently. The strongest coverage
        // keeps the native selection, IME decorations and glyph interiors intact.
        int pass = std::min({int(GetBValue(w)) - GetBValue(b), int(GetGValue(w)) - GetGValue(b),
                             int(GetRValue(w)) - GetRValue(b)});
        state.coverage[i] = static_cast<BYTE>(255 - std::clamp(pass, 0, 255));
    }
    const auto& colors = state.surface.colors;
    if (colors.backdrop && !colors.highContrast) {
        const int radius = std::clamp(MulDiv(1, state.surface.dpi, 96), 1, 3);
        const int backing = colors.dark ? 7 : 255;
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const size_t i = size_t(y) * width + x;
                if (state.coverage[i] == 255) continue;
                BYTE edge = state.coverage[i];
                for (int d = 1; d <= radius; ++d) {
                    if (x >= d) edge = std::max(edge, state.coverage[i - d]);
                    if (x + d < width) edge = std::max(edge, state.coverage[i + d]);
                    if (y >= d) edge = std::max(edge, state.coverage[i - d * width]);
                    if (y + d < height) edge = std::max(edge, state.coverage[i + d * width]);
                }
                if (!edge) continue;
                const int opacity = edge * 160 / 255;
                const auto tint = [=](int component) {
                    return (component * (255 - opacity) + backing * opacity + 127) / 255;
                };
                const DWORD bg = background[i];
                const DWORD alpha = opacity + ((bg >> 24) * (255 - opacity) + 127) / 255;
                background[i] = (alpha << 24) | RGB(tint(GetRValue(bg)), tint(GetGValue(bg)), tint(GetBValue(bg)));
            }
        }
    }
    for (size_t i = 0; i < count; ++i) {
        const DWORD b = black[i];
        const int pass = 255 - state.coverage[i];
        if (pass == 255) continue;
        if (pass == 0) {
            background[i] = b | 0xff000000u;
            continue;
        }
        const DWORD bg = background[i];
        const auto over = [pass](BYTE ink, BYTE underneath) {
            return std::min(255, int(ink) + (int(underneath) * pass + 127) / 255);
        };
        const int a = 255 - pass + (int(bg >> 24) * pass + 127) / 255;
        background[i] =
            (DWORD(a) << 24) | RGB(over(GetRValue(b), GetRValue(bg)), over(GetGValue(b), GetGValue(bg)),
                                   over(GetBValue(b), GetBValue(bg)));
    }
}

void drawHint(HWND edit, EntryHint& hint, int w, int h) {
    auto font = reinterpret_cast<HFONT>(SendMessageW(edit, WM_GETFONT, 0, 0));
    if (!hint.font) {
        auto previous = SelectObject(hint.surfaceTile.dc,
                                     font ? static_cast<HGDIOBJ>(font) : GetStockObject(DEFAULT_GUI_FONT));
        wchar_t name[LF_FACESIZE]{};
        GetTextFaceW(hint.surfaceTile.dc, LF_FACESIZE, name);
        LOGFONTW logical{};
        GetObjectW(GetCurrentObject(hint.surfaceTile.dc, OBJ_FONT), sizeof(logical), &logical);
        SelectObject(hint.surfaceTile.dc, previous);
        FontFamily family(name), fallback(L"Noto Sans CJK SC");
        auto* face = family.GetLastStatus() == Ok     ? &family
                     : fallback.GetLastStatus() == Ok ? &fallback
                                                      : FontFamily::GenericSansSerif();
        hint.font = std::make_unique<Font>(face, float(std::max(1L, std::abs(logical.lfHeight))),
                                           FontStyleRegular, UnitPixel);
    }
    RECT rect{};
    SendMessageW(edit, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&rect));
    rect.left += std::max(1, MulDiv(2, hint.surface.dpi, 96));
    Bitmap tile(w, h, w * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE*>(hint.surfaceTile.pixels));
    Graphics g(&tile);
    g.SetPageUnit(UnitPixel);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    StringFormat format(StringFormat::GenericTypographic());
    format.SetFormatFlags(StringFormatFlagsNoWrap);
    format.SetLineAlignment(StringAlignmentCenter);
    format.SetTrimming(StringTrimmingEllipsisCharacter);
    drawLegibleText(
        g, hint.text.c_str(), -1, *hint.font,
        RectF(float(rect.left), float(rect.top), float(rect.right - rect.left), float(rect.bottom - rect.top)),
        format, hint.surface.colors.muted, hint.surface.colors, hint.surface.dpi / 96.f);
}

void drawEntryCaret(HWND edit, EntryHint& hint, int w, int h) {
    GUITHREADINFO gui{};
    gui.cbSize = sizeof(gui);
    if (!GetGUIThreadInfo(GetWindowThreadProcessId(edit, nullptr), &gui) || gui.hwndCaret != edit ||
        gui.hwndFocus != edit)
        return;
    DWORD begin = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&begin), reinterpret_cast<LPARAM>(&end));
    if (begin != end) return;
    RECT r = gui.rcCaret;
    r.right = std::max(r.left + 1, r.right);
    r.left = std::clamp<LONG>(r.left, 0, w);
    r.right = std::clamp<LONG>(r.right, 0, w);
    const auto ink = hint.surface.colors.ink;
    const DWORD argb = 0xff000000u | RGB(GetBValue(ink), GetGValue(ink), GetRValue(ink));
    for (int y = std::max(0L, r.top); y < std::min<LONG>(h, r.bottom); ++y)
        std::fill(hint.surfaceTile.pixels + y * w + r.left, hint.surfaceTile.pixels + y * w + r.right, argb);
}

LRESULT CALLBACK entryProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& hint = *reinterpret_cast<EntryHint*>(data);
    switch (msg) {
    case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, entryProc, id);
        delete &hint;
        return DefSubclassProc(hwnd, msg, wp, lp);
    case WM_ERASEBKGND:
        if (hint.matte == Matte::None) return 1;
        break;
    case WM_PAINT:
    case WM_PRINTCLIENT:
        if (hint.matte != Matte::None) break;
        if (wp) {
            if (paintEntry(hwnd, hint.surface, reinterpret_cast<HDC>(wp), false)) return 0;
        } else if (msg == WM_PAINT) {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd, &paint);
            if (!paintEntry(hwnd, hint.surface, dc, false))
                DefSubclassProc(hwnd, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
            EndPaint(hwnd, &paint);
            return 0;
        }
        break;
    case WM_SETFONT:
        hint.font.reset();
        break;
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_ENDCOMPOSITION:
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        hint.composing = msg == WM_IME_STARTCOMPOSITION;
        [[fallthrough]];
    case WM_CHAR:
    case WM_KEYDOWN:
    case WM_SETTEXT:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_IME_COMPOSITION:
    case WM_IME_CHAR:
    case EM_REPLACESEL:
    case EM_SETSEL:
    case WM_PASTE:
    case WM_CLEAR:
    case WM_CUT:
    case WM_UNDO:
    case EM_UNDO:
    case WM_MOUSEMOVE: {
        LRESULT result = DefSubclassProc(hwnd, msg, wp, lp);
        if (IsWindow(hwnd) && (msg != WM_MOUSEMOVE || (wp & MK_LBUTTON))) invalidateControl(hwnd);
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
        const COLORREF base = t.dark ? RGB(48, 89, 144) : mix(t.accent, RGB(42, 69, 127), .34f);
        top = mix(base, white, .06f + .10f * over);
        bottom = mix(base, RGB(41, 56, 114), .32f + .27f * down);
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
        const BYTE upperAlpha = t.highContrast ? 255 : strong ? 209 : 62;
        const BYTE lowerAlpha = t.highContrast ? 255 : strong ? 230 : 40;
        LinearGradientBrush fill(PointF(0.f, 0.f), PointF(0.f, height), color(top, upperAlpha),
                                 color(bottom, lowerAlpha));
        g.FillPath(&fill, &shape);
        if (t.highContrast) {
            Pen border(color(edge), 1.5f);
            g.DrawPath(&border, &shape);
        } else {
            LinearGradientBrush edgeLight(PointF(0.f, 0.f), PointF(width * .30f, height),
                                          color(mix(edge, white, .85f), strong ? 177 : 217),
                                          color(edge, strong ? 147 : 122));
            Pen border(&edgeLight, 1.05f);
            g.DrawPath(&border, &shape);
            GraphicsPath lip;
            pill(lip, inset + 1.1f, inset + 1.1f, width - 2.f * (inset + 1.1f), height - 2.f * (inset + 1.1f));
            LinearGradientBrush reflection(PointF(0.f, 1.f), PointF(0.f, height - 2.f),
                                           color(white, strong ? 98 : 68), color(white, 9));
            Pen gleam(&reflection, .8f);
            g.DrawPath(&gleam, &lip);
        }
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
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        drawLegibleText(g, label, -1, *s.labelFont, RectF(left, down * .7f, right - left, height),
                        format, ink, t);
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
        state->labelFont = std::make_unique<Font>(family, 13.5f, FontStyleBold, UnitPixel);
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

HBRUSH entryColors(HWND edit, HDC dc, WidgetSurface& surface) {
    DWORD_PTR data = 0;
    Matte matte = Matte::None;
    if (GetWindowSubclass(edit, entryProc, 1, &data)) matte = reinterpret_cast<EntryHint*>(data)->matte;
    SetTextColor(dc, surface.colors.ink);
    SetBkMode(dc, TRANSPARENT);
    const COLORREF bg = matte == Matte::Black   ? RGB(0, 0, 0)
                        : matte == Matte::White ? RGB(255, 255, 255)
                                                : surface.colors.field;
    SetBkColor(dc, bg);
    SetDCBrushColor(dc, bg);
    return static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
}

bool paintEntry(HWND edit, WidgetSurface& surface, HDC destination, bool includeCaret) {
    DWORD_PTR data = 0;
    if (!GetWindowSubclass(edit, entryProc, 1, &data) || !destination) return false;
    auto& state = *reinterpret_cast<EntryHint*>(data);
    RECT source{}, parentBounds{};
    GetClientRect(edit, &source);
    const int w = source.right, h = source.bottom;
    if (w <= 0 || h <= 0) return true;
    if (state.matte != Matte::None || !state.surfaceTile.ensure(destination, w, h)) return false;
    HWND parent = GetParent(edit);
    MapWindowPoints(edit, parent, reinterpret_cast<POINT*>(&source), 2);
    GetClientRect(parent, &parentBounds);
    surface.blit(state.surfaceTile.dc, parentBounds.right, parentBounds.bottom, source, {0, 0});
    GdiFlush();
    if (!state.composing && GetWindowTextLengthW(edit) == 0) {
        drawHint(edit, state, w, h);
    } else {
        if (!state.black.ensure(destination, w, h) || !state.white.ensure(destination, w, h)) return false;
        // Print the same native layout twice. The selected range, scroll position and
        // IME decoration all come from the real EDIT. Only their backgrounds differ.
        RECT r{0, 0, w, h};
        state.matte = Matte::Black;
        FillRect(state.black.dc, &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        SendMessageW(edit, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(state.black.dc), PRF_CLIENT);
        state.matte = Matte::White;
        FillRect(state.white.dc, &r, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        SendMessageW(edit, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(state.white.dc), PRF_CLIENT);
        state.matte = Matte::None;
        GdiFlush();
        compositeNativeInk(state, w, h);
    }
    if (includeCaret) drawEntryCaret(edit, state, w, h);
    BitBlt(destination, 0, 0, w, h, state.surfaceTile.dc, 0, 0, SRCCOPY);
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
    const float scale = std::max(1, surface.dpi) / 96.f;
    if (state->buffer.ensure(item.hDC, w, h)) {
        surface.blit(state->buffer.dc, bounds.right, bounds.bottom, source, {0, 0});
        GdiFlush();
        {
            Bitmap tile(w, h, w * 4, PixelFormat32bppPARGB, reinterpret_cast<BYTE*>(state->buffer.pixels));
            Graphics graphics(&tile);
            render(graphics, w, h, scale, surface.colors, *state, item.itemState);
        }
        BitBlt(item.hDC, item.rcItem.left, item.rcItem.top, w, h, state->buffer.dc, 0, 0, SRCCOPY);
    } else {
        surface.blit(item.hDC, bounds.right, bounds.bottom, source, {item.rcItem.left, item.rcItem.top});
        Graphics graphics(item.hDC);
        graphics.TranslateTransform(static_cast<float>(item.rcItem.left), static_cast<float>(item.rcItem.top));
        render(graphics, w, h, scale, surface.colors, *state, item.itemState);
    }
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
