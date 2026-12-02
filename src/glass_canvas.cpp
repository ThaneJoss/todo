#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <array>
#include <cmath>

#include "glass_canvas.h"

namespace glass {
using namespace Gdiplus;

Theme theme(bool dark, bool highContrast, bool backdrop) {
    if (highContrast) {
        return {dark,
                true,
                false,
                GetSysColor(COLOR_WINDOWTEXT),
                GetSysColor(COLOR_WINDOWTEXT),
                GetSysColor(COLOR_HIGHLIGHT),
                GetSysColor(COLOR_WINDOW),
                GetSysColor(COLOR_WINDOW),
                GetSysColor(COLOR_HIGHLIGHT),
                GetSysColor(COLOR_WINDOWTEXT)};
    }
    if (dark) {
        return {true,
                false,
                backdrop,
                RGB(239, 243, 255),
                RGB(175, 186, 212),
                RGB(158, 183, 255),
                RGB(36, 44, 66),
                RGB(42, 51, 75),
                RGB(55, 69, 104),
                RGB(78, 92, 124)};
    }
    return {false,
            false,
            backdrop,
            RGB(30, 39, 62),
            RGB(78, 91, 117),
            RGB(65, 88, 174),
            RGB(241, 245, 253),
            RGB(248, 250, 255),
            RGB(219, 228, 249),
            RGB(169, 183, 209)};
}

namespace {
Color color(COLORREF rgb, BYTE alpha = 255) {
    return Color(alpha, GetRValue(rgb), GetGValue(rgb), GetBValue(rgb));
}

RectF logical(RECT r, float scale) {
    return RectF(r.left / scale, r.top / scale, (r.right - r.left) / scale, (r.bottom - r.top) / scale);
}

void roundedPath(GraphicsPath& path, RectF r, float radius) {
    float d = std::min({2.0f * radius, r.Width, r.Height});
    if (d <= 0) return;
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
    path.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
    path.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
    path.CloseFigure();
}

struct Curve {
    PointF p0, p1, p2, p3;
};

// One continuous cut-glass strip. Its first pass goes behind the lifted
// left-hand turn, then the front face emerges and sweeps out to the right.
const Curve ribbon[] = {{{-2, 100}, {28, 107}, {111, 85}, {148, 48}},
                        {{148, 48}, {181, 19}, {136, 6}, {105, 21}},
                        {{105, 21}, {66, 39}, {73, 76}, {102, 89}},
                        {{102, 89}, {140, 106}, {207, 82}, {251, 24}}};

PointF ribbonPoint(float t, float across) {
    int index = std::min(3, static_cast<int>(t));
    float u = t - index, v = 1 - u;
    const auto& c = ribbon[index];
    float x = v * v * v * c.p0.X + 3 * v * v * u * c.p1.X + 3 * v * u * u * c.p2.X + u * u * u * c.p3.X;
    float y = v * v * v * c.p0.Y + 3 * v * v * u * c.p1.Y + 3 * v * u * u * c.p2.Y + u * u * u * c.p3.Y;
    float dx = v * v * (c.p1.X - c.p0.X) + 2 * v * u * (c.p2.X - c.p1.X) + u * u * (c.p3.X - c.p2.X);
    float dy = v * v * (c.p1.Y - c.p0.Y) + 2 * v * u * (c.p2.Y - c.p1.Y) + u * u * (c.p3.Y - c.p2.Y);
    float length = std::hypot(dx, dy);
    float halfWidth =
        4.0f + 8.0f * std::pow(std::sin(0.9f * t + 0.45f), 2.0f) + 4.0f * std::pow(std::sin(1.5f * t), 2.0f);
    return {x - dy / length * halfWidth * across, y + dx / length * halfWidth * across};
}

constexpr int Samples = 76;
void face(Graphics& g, Brush& fill, float begin, float end, float sideA, float sideB) {
    std::array<PointF, 2 * (Samples + 1)> polygon;
    for (int i = 0; i <= Samples; ++i) {
        float t = begin + (end - begin) * i / Samples;
        polygon[i] = ribbonPoint(t, sideA);
        polygon[polygon.size() - 1 - i] = ribbonPoint(t, sideB);
    }
    g.FillPolygon(&fill, polygon.data(), static_cast<int>(polygon.size()));
}

void renderRibbon(Graphics& g, bool dark) {
    const REAL stops[] = {0.0f, 0.23f, 0.48f, 0.72f, 1.0f};
    const PointF start(-3, 103), end(251, 35);
    const Color body[] = {Color(0, 142, 204, 255), Color(115, 126, 205, 239), Color(210, 166, 151, 239),
                          Color(190, 145, 192, 249), Color(115, 139, 229, 232)};
    const Color bottom[] = {Color(0, 81, 121, 207), Color(109, 113, 161, 204), Color(165, 131, 120, 183),
                            Color(139, 129, 157, 209), Color(99, 111, 171, 185)};
    const Color light[] = {Color(0, 255, 255, 255), Color(153, 235, 255, 255), Color(233, 255, 250, 255),
                           Color(223, 224, 249, 255), Color(133, 227, 255, 255)};
    const Color shade[] = {Color(0, 100, 160, 216), Color(77, 123, 194, 235), Color(138, 139, 117, 207),
                           Color(118, 139, 173, 228), Color(64, 153, 224, 234)};
    const Color darkBody[] = {Color(0, 111, 187, 223), Color(155, 90, 158, 197), Color(217, 142, 135, 217),
                              Color(199, 99, 152, 218), Color(117, 121, 212, 219)};
    const Color darkBottom[] = {Color(0, 91, 112, 184), Color(130, 77, 116, 166), Color(190, 91, 84, 141),
                                Color(175, 88, 113, 163), Color(111, 79, 145, 158)};
    LinearGradientBrush volume(start, end, body[0], body[4]);
    LinearGradientBrush rim(start, end, bottom[0], bottom[4]);
    LinearGradientBrush highlight(start, end, light[0], light[4]);
    LinearGradientBrush refraction(start, end, shade[0], shade[4]);
    volume.SetInterpolationColors(dark ? darkBody : body, stops, 5);
    rim.SetInterpolationColors(dark ? darkBottom : bottom, stops, 5);
    highlight.SetInterpolationColors(light, stops, 5);
    refraction.SetInterpolationColors(shade, stops, 5);
    volume.SetWrapMode(WrapModeTileFlipXY);
    rim.SetWrapMode(WrapModeTileFlipXY);
    highlight.SetWrapMode(WrapModeTileFlipXY);
    refraction.SetWrapMode(WrapModeTileFlipXY);

    // Split only at the rear corner, so the crossing is drawn back-to-front.
    // The broad face is translucent; the trapped-light rim is much brighter.
    const float breaks[] = {0.0f, 1.9f, 4.0f};
    for (int part = 0; part < 2; ++part) {
        float a = breaks[part], b = breaks[part + 1];
        face(g, volume, a, b, -1.0f, 1.0f);
        // A widening reflection fades along the bevel. Low-opacity overlapping
        // bands keep a soft convex face between its two sharp optical edges.
        const Color reflection[] = {Color(0, 230, 255, 255), Color(17, 228, 251, 253), Color(27, 239, 235, 255),
                                    Color(22, 235, 250, 255), Color(13, 227, 254, 251)};
        LinearGradientBrush bloom(start, end, reflection[0], reflection[4]);
        bloom.SetInterpolationColors(reflection, stops, 5);
        bloom.SetWrapMode(WrapModeTileFlipXY);
        for (int i = 0; i < 7; ++i) face(g, bloom, a, b, -0.88f + 0.032f * i, 0.38f - 0.13f * i);
        face(g, refraction, a, b, 0.35f, 0.82f);
        face(g, rim, a, b, 0.76f, 1.0f);
        face(g, highlight, a, b, -1.0f, -0.82f);
        face(g, highlight, a, b, 0.63f, 0.70f);
    }
}

void drawRibbon(Graphics& g, RectF area, bool dark) {
    if (area.Width < 24 || area.Height < 12) return;
    // One supersampled, premultiplied tile per palette stays sharp at normal
    // desktop scaling. Only bytes are cached so teardown needs no GDI+ token.
    constexpr int W = 750, H = 342;
    struct Tile {
        std::array<BYTE, W * H * 4> data{};
        bool ready = false;
    };
    static Tile tiles[2];
    auto& tile = tiles[dark ? 1 : 0];
    Bitmap image(W, H, W * 4, PixelFormat32bppPARGB, tile.data.data());
    if (!tile.ready) {
        Graphics art(&image);
        art.SetPageUnit(UnitPixel);
        art.SetSmoothingMode(SmoothingModeAntiAlias);
        art.ScaleTransform(3.0f, 3.0f);
        renderRibbon(art, dark);
        art.Flush(FlushIntentionSync);
        tile.ready = true;
    }
    auto saved = g.Save();
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    g.DrawImage(&image, area, 0, 0, W, H, UnitPixel);
    g.Restore(saved);
}

void card(Graphics& g, const RectF& rect, float radius, const Theme& t, bool composer, bool focused) {
    if (rect.Width < 2 || rect.Height < 2) return;
    GraphicsPath outline;
    roundedPath(outline, rect, radius);
    if (t.highContrast) {
        SolidBrush fill(color(t.panel));
        Pen line(color(focused ? t.accent : t.edge), focused ? 2.0f : 1.0f);
        g.FillPath(&fill, &outline);
        g.DrawPath(&line, &outline);
        return;
    }
    GraphicsPath shadow;
    RectF offset(rect.X, rect.Y + 1.6f, rect.Width, rect.Height);
    roundedPath(shadow, offset, radius);
    SolidBrush shade(t.dark ? Color(37, 0, 3, 15) : Color(22, 72, 82, 130));
    g.FillPath(&shade, &shadow);
    const COLORREF base = composer ? t.field : t.panel;
    // Native child controls paint opaque backgrounds. Match the material's
    // interior exactly and put translucency in its shadow and optical edges.
    SolidBrush fill(color(base));
    g.FillPath(&fill, &outline);
    LinearGradientBrush edge(PointF(rect.X, rect.Y), PointF(rect.GetRight(), rect.GetBottom()),
                             t.dark ? Color(114, 164, 187, 224) : Color(246, 255, 255, 255),
                             t.dark ? Color(95, 88, 95, 131) : Color(207, 173, 183, 210));
    Pen rim(&edge, 1.0f);
    g.DrawPath(&rim, &outline);
    if (focused) {
        Pen focus(color(t.accent), 1.8f);
        g.DrawPath(&focus, &outline);
    }
}

void progressTrack(Graphics& g, RectF r, float value, const Theme& t) {
    if (r.Width < 1 || r.Height < 1) return;
    GraphicsPath path;
    roundedPath(path, r, r.Height / 2);
    SolidBrush track(color(t.highContrast ? t.edge : t.selected));
    g.FillPath(&track, &path);
    value = std::clamp(value, 0.0f, 1.0f);
    if (value <= 0) return;
    r.Width *= value;
    GraphicsPath amount;
    roundedPath(amount, r, r.Height / 2);
    SolidBrush fill(color(t.accent));
    g.FillPath(&fill, &amount);
}
} // namespace

void paint(BYTE* pixels, int width, int height, int dpi, const Theme& t, const Layout& layout,
           bool inputFocused, void (*foreground)(Graphics&, void*), void* context) {
    if (!pixels || width <= 0 || height <= 0) return;
    const float scale = std::max(1, dpi) / 96.0f;
    const float w = width / scale, h = height / scale;
    Bitmap bitmap(width, height, width * 4, PixelFormat32bppPARGB, pixels);
    Graphics g(&bitmap);
    g.SetPageUnit(UnitPixel);
    g.ScaleTransform(scale, scale);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    g.SetCompositingMode(CompositingModeSourceCopy);
    if (t.highContrast) {
        g.Clear(color(t.panel));
    } else {
        const BYTE alpha = t.backdrop ? 207 : 255;
        const Color top = t.dark ? Color(alpha, 31, 44, 69) : Color(alpha, 231, 241, 255);
        const Color lower = t.dark ? Color(alpha, 37, 37, 60) : Color(alpha, 229, 226, 242);
        LinearGradientBrush base(PointF(0, 0), PointF(w, h), top, lower);
        base.SetWrapMode(WrapModeTileFlipXY);
        g.FillRectangle(&base, 0.0f, 0.0f, w, h);
    }
    g.SetCompositingMode(CompositingModeSourceOver);
    const RectF list = logical(layout.listCard, scale);
    if (!t.highContrast) {
        float artHeight = std::clamp(list.Y - 54.0f, 34.0f, 98.0f);
        float artWidth = std::min({w * 0.52f, artHeight * 2.30f, 249.0f});
        drawRibbon(g, RectF(w - artWidth + 4.0f, list.Y - artHeight - 5.0f, artWidth, artHeight), t.dark);
        GraphicsPath boundary;
        roundedPath(boundary, RectF(0.5f, 0.5f, w - 1, h - 1), 15.0f);
        Pen outline(t.dark ? Color(80, 143, 157, 193) : Color(170, 255, 255, 255), 1.0f);
        g.DrawPath(&outline, &boundary);
    }
    card(g, list, 17, t, false, false);
    card(g, logical(layout.composer, scale), 16, t, true, inputFocused);
    if (foreground) foreground(g, context);
    g.Flush(FlushIntentionSync);
}

void paintProgress(BYTE* pixels, int width, int height, int stride, RECT track, const Theme& t,
                   float progress) {
    Bitmap bitmap(width, height, stride, PixelFormat32bppPARGB, pixels);
    Graphics g(&bitmap);
    g.SetPageUnit(UnitPixel);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    progressTrack(g, logical(track, 1.0f), progress, t);
    g.Flush(FlushIntentionSync);
}
} // namespace glass
