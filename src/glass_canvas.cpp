#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>

#include "glass_canvas.h"
#include "glass_text.h"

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
                RGB(249, 252, 255),
                RGB(224, 235, 239),
                RGB(151, 216, 243),
                RGB(14, 23, 30),
                RGB(19, 29, 37),
                RGB(48, 76, 88),
                RGB(130, 156, 169)};
    }
    return {false,
            false,
            backdrop,
            RGB(16, 28, 38),
            RGB(36, 48, 59),
            RGB(27, 76, 130),
            RGB(246, 250, 250),
            RGB(249, 252, 252),
            RGB(197, 222, 230),
            RGB(111, 140, 153)};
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

float reflectionBand(float distance, float halfWidth) {
    const float x = distance / halfWidth;
    const float envelope = std::max(0.f, 1.f - x * x);
    return envelope * envelope;
}

// Source-over on the existing BGRA premultiplied substrate. In particular,
// lighting an already transparent edge must not make the entire pixel opaque.
void glaze(BYTE* pixel, float amount, COLORREF source) {
    const int a = static_cast<int>(std::clamp(amount, 0.f, 1.f) * 255.f + .5f);
    if (!a) return;
    const int rest = 255 - a;
    pixel[0] = static_cast<BYTE>((GetBValue(source) * a + pixel[0] * rest + 127) / 255);
    pixel[1] = static_cast<BYTE>((GetGValue(source) * a + pixel[1] * rest + 127) / 255);
    pixel[2] = static_cast<BYTE>((GetRValue(source) * a + pixel[2] * rest + 127) / 255);
    pixel[3] = static_cast<BYTE>(a + (pixel[3] * rest + 127) / 255);
}

// Fill only part of the transmission behind the existing paint. Unfilled
// coverage is still composed by Windows against the actual window stack.
void refract(BYTE* pixel, const BackdropSampler& source, float screenX, float screenY, float nx, float ny,
             float depthFraction, float bezelPixels, float cover) {
    const float sinI = std::clamp(1.f - depthFraction, 0.f, .99f);
    if (sinI < .08f) return;
    constexpr float airToGlass = 1.f / 1.47f;
    const float sinT = airToGlass * sinI;
    const float cosI = std::sqrt(1.f - sinI * sinI);
    const float cosT = std::sqrt(1.f - sinT * sinT);
    const float offset = 1.45f * bezelPixels * (sinI * cosT - cosI * sinT) / (cosI * cosT + sinI * sinT);
    const int a = static_cast<int>((255 - pixel[3]) * .92f * sinI * cover + .5f);
    if (!a) return;
    COLORREF sample{};
    // An icon or an unknown surface can cover either end of the ray.
    if (!source.sample(source.context, screenX, screenY, sample)) return;
    if (!source.sample(source.context, screenX - nx * offset, screenY - ny * offset, sample)) return;
    pixel[0] += static_cast<BYTE>((GetBValue(sample) * a + 127) / 255);
    pixel[1] += static_cast<BYTE>((GetGValue(sample) * a + 127) / 255);
    pixel[2] += static_cast<BYTE>((GetRValue(sample) * a + 127) / 255);
    pixel[3] += static_cast<BYTE>(a);
}

// Light on the bevel changes with the normal and its position relative to
// the cursor. Only a narrow perimeter needs shading; the center stays clear.
void lensEdges(BYTE* pixels, int w, int h, RectF box, float radius, float scale, Light light, bool outer,
               bool focused, const Theme& t, const BackdropSampler& source, POINT origin) {
    if (box.Width < 2 || box.Height < 2) return;
    radius = std::min({radius, box.Width / 2, box.Height / 2});
    const float halfW = box.Width / 2, halfH = box.Height / 2;
    const float inv = 1.f / scale;
    const float depth = outer ? 7.5f : 5.7f;
    const float lightX = -.64f + .77f * (light.x - .24f);
    const float lightY = -.88f + .72f * (light.y - .12f);
    const float x0 = box.X, x1 = box.GetRight(), y0 = box.Y, y1 = box.GetBottom();
    const int left = std::max(0, static_cast<int>(std::floor((x0 - 1.f) * scale)));
    const int right = std::min(w, static_cast<int>(std::ceil((x1 + 1.f) * scale)));
    const int top = std::max(0, static_cast<int>(std::floor((y0 - 1.f) * scale)));
    const int bottom = std::min(h, static_cast<int>(std::ceil((y1 + 1.f) * scale)));
    const int interiorLeft = static_cast<int>(std::ceil((x0 + radius + 1.f) * scale));
    const int interiorRight = static_cast<int>(std::floor((x1 - radius - 1.f) * scale));
    for (int y = top; y < bottom; ++y) {
        const float py = (y + .5f) * inv;
        const float cy = py - y0 - halfH, qy = std::abs(cy) - (halfH - radius);
        const bool crossesInterior = py > y0 + depth + 1 && py < y1 - depth - 1;
        for (int x = left; x < right; ++x) {
            if (crossesInterior && x == interiorLeft && interiorRight > interiorLeft) {
                if (interiorRight >= right) break;
                x = interiorRight;
            }
            const float px = (x + .5f) * inv;
            const float cx = px - x0 - halfW, qx = std::abs(cx) - (halfW - radius);
            const float vx = std::max(0.f, qx), vy = std::max(0.f, qy);
            const float length = std::sqrt(vx * vx + vy * vy);
            const float d = radius - length - std::min(std::max(qx, qy), 0.f);
            if (d < -0.8f || d > depth + .5f) continue;
            float nx = length > 0 ? vx / length : (qx > qy ? 1.f : 0.f);
            float ny = length > 0 ? vy / length : (qx > qy ? 0.f : 1.f);
            if (cx < 0) nx = -nx;
            if (cy < 0) ny = -ny;
            // The long straight sides pick up a gradual change in reflection
            // too, like light from a nearby broad source rather than a spot.
            const float lx = lightX - .52f * cx / box.Width, ly = lightY - .52f * cy / box.Height;
            const float lightLength = std::max(.025f, std::sqrt(lx * lx + ly * ly));
            const float toward = std::clamp((nx * lx + ny * ly) / lightLength, -1.f, 1.f);
            const float facing = std::max(0.f, toward), away = std::max(0.f, -toward);
            BYTE* pixel = pixels + (static_cast<size_t>(y) * w + x) * 4;
            const float cover = std::clamp((d + .78f) * scale, 0.f, 1.f);
            if (source.sample && t.backdrop && d >= 0.f && d < depth)
                refract(pixel, source, origin.x + x + .5f, origin.y + y + .5f, nx, ny, d / depth, depth * scale,
                        cover);
            const float rim = reflectionBand(d - .44f, .9f + .25f * inv);
            const float hollow = reflectionBand(d - depth * .29f, depth * .31f);
            const float inner = reflectionBand(d - depth * (.54f + .10f * away), depth * .33f);
            const float specular = facing * facing * facing * facing, counter = away * away * away * away;
            glaze(pixel, cover * (.12f + .28f * away) * hollow, RGB(8, 20, 25));
            glaze(pixel, cover * (.025f + .30f * counter) * inner, RGB(232, 249, 254));
            glaze(pixel, cover * (.11f + .84f * specular + .24f * counter) * rim, RGB(250, 255, 255));
            if (focused) glaze(pixel, cover * .90f * reflectionBand(d - .66f, 1.03f), t.accent);
        }
    }
}

void shell(Graphics& g, float width, float height, const Theme& t) {
    if (t.highContrast) {
        g.Clear(color(t.panel));
        return;
    }
    const RectF box(1, 1, width - 2, height - 2);
    const COLORREF cool = t.dark ? RGB(14, 22, 29) : RGB(242, 249, 250);
    const COLORREF neutral = t.dark ? RGB(18, 23, 28) : RGB(232, 241, 243);
    const Color shade[] = {color(cool, t.backdrop ? (t.dark ? 94 : 72) : 255),
                           color(cool, t.backdrop ? (t.dark ? 87 : 64) : 255),
                           color(neutral, t.backdrop ? (t.dark ? 49 : 27) : 255)};
    const REAL stops[] = {0, 0.29f, 1};
    // On a layered HWND zero coverage outside the silhouette also defines
    // its hit-testable shape. Retain those zeros when the window is resized.
    g.Clear(t.backdrop ? Color(0, 0, 0, 0) : color(neutral));
    if (box.Width < 2 || box.Height < 2) return;
    GraphicsPath shape;
    roundedPath(shape, box, 21);
    LinearGradientBrush mist(PointF(0, 0), PointF(width, height * 0.07f), shade[0], shade[2]);
    mist.SetInterpolationColors(shade, stops, 3);
    mist.SetWrapMode(WrapModeTileFlipXY);
    g.SetCompositingMode(CompositingModeSourceOver);
    g.FillPath(&mist, &shape);
}

void card(Graphics& g, const RectF& box, float radius, const Theme& t, bool composer, bool focused) {
    if (box.Width < 2 || box.Height < 2) return;
    GraphicsPath outline;
    roundedPath(outline, box, radius);
    if (t.highContrast) {
        SolidBrush fill(color(t.panel));
        Pen line(color(focused ? t.accent : t.edge), focused ? 2.0f : 1.0f);
        g.FillPath(&fill, &outline);
        g.DrawPath(&line, &outline);
        return;
    }
    GraphicsPath shadow;
    roundedPath(shadow, RectF(box.X, box.Y + 1.3f, box.Width, box.Height), radius);
    Pen contact(t.dark ? Color(69, 0, 5, 9) : Color(47, 22, 44, 50), 2.0f);
    g.DrawPath(&contact, &shadow);
    const COLORREF tint = composer ? t.field : t.panel;
    const BYTE facingLight = composer ? 64 : 39;
    const BYTE awayFromLight = composer ? 50 : 25;
    LinearGradientBrush glass(PointF(box.X, box.Y), PointF(box.GetRight(), box.GetBottom()),
                              color(tint, t.backdrop ? facingLight : 255),
                              color(tint, t.backdrop ? awayFromLight : 255));
    glass.SetWrapMode(WrapModeTileFlipXY);
    g.FillPath(&glass, &outline);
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

void drawLegibleText(Graphics& g, const wchar_t* text, int length, const Font& font, const RectF& bounds,
                     const StringFormat& format, COLORREF ink, const Theme& t, float dip) {
    if (!text || !*text || length == 0 || bounds.Width <= 0 || bounds.Height <= 0) return;
    if (t.backdrop && !t.highContrast) {
        // A small feathered backing follows the measured text, not the width
        // of its row. This preserves the clear glass between and after labels.
        const int tone = (54 * GetRValue(ink) + 183 * GetGValue(ink) + 19 * GetBValue(ink)) / 256;
        const bool darkInkOnLight = !t.dark && tone < 135;
        const COLORREF backing = tone < 135 ? RGB(253, 255, 255) : RGB(5, 14, 21);
        RectF measured;
        if (g.MeasureString(text, length, &font, bounds, &format, &measured) == Ok &&
            measured.Intersect(bounds)) {
            measured.Inflate(6.5f * dip, 2.5f * dip);
            GraphicsPath path;
            roundedPath(path, measured, measured.Height / 2.f);
            PathGradientBrush film(&path);
            const BYTE filmAlpha = darkInkOnLight ? 158 : (tone < 135 ? 103 : 119);
            film.SetCenterColor(color(backing, filmAlpha));
            Color outside = color(backing, 0);
            INT count = 1;
            film.SetSurroundColors(&outside, &count);
            film.SetFocusScales(std::clamp(1.f - 19.f * dip / measured.Width, 0.f, .93f), .23f);
            g.FillPath(&film, &path);
        }
        // Keep the foreground itself hinted by DrawString. The opposing
        // subpixel keyline preserves individual strokes over twigs and glare.
        SolidBrush halo(color(backing, darkInkOnLight ? 150 : 110));
        const float spread = (darkInkOnLight ? 1.25f : .85f) * dip;
        const PointF directions[] = {{-spread, 0}, {spread, 0}, {0, -spread}, {0, spread}};
        for (const auto& offset : directions) {
            RectF shadow = bounds;
            shadow.Offset(offset.X, offset.Y);
            g.DrawString(text, length, &font, shadow, &format, &halo);
        }
    }
    SolidBrush foreground(color(ink));
    g.DrawString(text, length, &font, bounds, &format, &foreground);
}

void paint(BYTE* pixels, int width, int height, int dpi, const Theme& t, const Layout& layout,
           bool inputFocused, void (*foreground)(Graphics&, void*), void* context, Light light,
           BackdropSampler source, POINT origin) {
    if (!pixels || width <= 0 || height <= 0) return;
    const float scale = std::max(1, dpi) / 96.0f;
    const float w = width / scale, h = height / scale;
    const RectF list = logical(layout.listCard, scale);
    const RectF composer = logical(layout.composer, scale);
    {
        Bitmap bitmap(width, height, width * 4, PixelFormat32bppPARGB, pixels);
        Graphics g(&bitmap);
        g.SetPageUnit(UnitPixel);
        g.ScaleTransform(scale, scale);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        g.SetCompositingMode(CompositingModeSourceCopy);
        shell(g, w, h, t);
        g.SetCompositingMode(CompositingModeSourceOver);
        card(g, list, 18, t, false, false);
        card(g, composer, 20, t, true, inputFocused);
        if (foreground) foreground(g, context);
        g.Flush(FlushIntentionSync);
    }
    if (!t.highContrast) {
        lensEdges(pixels, width, height, RectF(1, 1, w - 2, h - 2), 21, scale, light, true, false, t, source,
                  origin);
        lensEdges(pixels, width, height, list, 18, scale, light, false, false, t, source, origin);
        lensEdges(pixels, width, height, composer, 20, scale, light, false, inputFocused, t, source, origin);
    }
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
