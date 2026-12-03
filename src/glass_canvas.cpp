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
    // A single dark tint supports light lettering across the entire transparent pane.
    if (backdrop || dark) {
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

void attenuate(BYTE* pixel, float amount) {
    const int a = static_cast<int>(std::clamp(amount, 0.f, 1.f) * 255.f + .5f);
    if (!a) return;
    const int rest = 255 - a;
    pixel[0] = static_cast<BYTE>((pixel[0] * rest + 127) / 255);
    pixel[1] = static_cast<BYTE>((pixel[1] * rest + 127) / 255);
    pixel[2] = static_cast<BYTE>((pixel[2] * rest + 127) / 255);
    pixel[3] = static_cast<BYTE>(a + (pixel[3] * rest + 127) / 255);
}

// Source a reflected ray from the local environment as well as the refracted
// ray. A constant backdrop has no color gradient, so both leave the DIB alone.
void shadeBevel(BYTE* pixel, const BackdropSampler& source, bool exteriorOnly, PointF screen, PointF normal,
                PointF light, float toward, float depthFraction, float bezelPixels, float cover) {
    const float sinI = std::clamp(1.f - depthFraction, 0.f, .99f);
    if (sinI < .08f || pixel[3] == 255) return;
    constexpr float airToGlass = 1.f / 1.47f;
    const float sinT = airToGlass * sinI;
    const float cosI = std::sqrt(1.f - sinI * sinI);
    const float cosT = std::sqrt(1.f - sinT * sinT);
    const float offset = 1.45f * bezelPixels * (sinI * cosT - cosI * sinT) / (cosI * cosT + sinI * sinT);
    // The projected reflection direction is the incoming light mirrored
    // about the local normal. Fresnel reflection grows at grazing incidence.
    const float grazing = 1.f - cosI;
    const float fresnel = .036f + .964f * grazing * grazing * grazing * grazing * grazing;
    const float lit = std::max(toward, 0.f);
    const float reflectedFraction = fresnel * (.12f + .88f * lit * lit);
    const float reach = bezelPixels * (.35f + .65f * sinI);
    const PointF reflectedDirection(2.f * toward * normal.X - light.X, 2.f * toward * normal.Y - light.Y);
    COLORREF incident{}, bent{}, reflected{};
    if (exteriorOnly) {
        // Adjacent desktop pixels can illuminate the shell. They cannot
        // identify the content underneath an inner panel or the whole window.
        const float tangent = -normal.Y * reflectedDirection.X + normal.X * reflectedDirection.Y;
        if (!source.outside(source.context, screen.X, screen.Y, normal.X, normal.Y, 0, incident) ||
            !source.outside(source.context, screen.X, screen.Y, normal.X, normal.Y, offset, bent))
            return;
        if (!source.outside(source.context, screen.X - normal.Y * reach * tangent,
                            screen.Y + normal.X * reach * tangent, normal.X, normal.Y, reach, reflected))
            reflected = bent;
    } else {
        if (!source.sample(source.context, screen.X, screen.Y, incident) ||
            !source.sample(source.context, screen.X - normal.X * offset, screen.Y - normal.Y * offset, bent))
            return;
        if (!source.sample(source.context, screen.X + reflectedDirection.X * reach,
                           screen.Y + reflectedDirection.Y * reach, reflected))
            reflected = bent;
    }

    // Mix measured colors, using the local RGB difference to retain live
    // transmission on flat areas and suppress sampling noise below one level.
    float transmission = cover * (exteriorOnly ? .53f : .94f) * sinI;
    const auto mix = [&](int bentChannel, int reflectedChannel) {
        return bentChannel + (reflectedChannel - bentChannel) * reflectedFraction;
    };
    const float r = mix(GetRValue(bent), GetRValue(reflected));
    const float g = mix(GetGValue(bent), GetGValue(reflected));
    const float b = mix(GetBValue(bent), GetBValue(reflected));
    const float variation = std::max({std::abs(r - GetRValue(incident)), std::abs(g - GetGValue(incident)),
                                      std::abs(b - GetBValue(incident))});
    transmission *= std::clamp(variation / 16.f, 0.f, 1.f);
    const int a = static_cast<int>((255 - pixel[3]) * transmission + .5f);
    pixel[0] += static_cast<BYTE>(b * a / 255.f + .5f);
    pixel[1] += static_cast<BYTE>(g * a / 255.f + .5f);
    pixel[2] += static_cast<BYTE>(r * a / 255.f + .5f);
    pixel[3] += static_cast<BYTE>(a);
}

void lensEdges(BYTE* pixels, int w, int h, RectF box, float radius, float scale, Light light, bool outer,
               const Theme& t, const BackdropSampler& source, POINT origin) {
    if (box.Width < 2 || box.Height < 2) return;
    radius = std::min({radius, box.Width / 2, box.Height / 2});
    const float halfW = box.Width / 2, halfH = box.Height / 2;
    const float inv = 1.f / scale;
    const float depth = outer ? 7.5f : 5.7f;
    const float lightX = 1.6f * (light.x - .5f), lightY = 1.6f * (light.y - .5f);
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
            if (d < 0.f || d >= depth) continue;
            float nx = length > 0 ? vx / length : (qx > qy ? 1.f : 0.f);
            float ny = length > 0 ? vy / length : (qx > qy ? 0.f : 1.f);
            if (cx < 0) nx = -nx;
            if (cy < 0) ny = -ny;
            // The long straight sides pick up a gradual change in reflection
            // too, like light from a nearby broad source rather than a spot.
            const float lx = lightX - .52f * cx / box.Width, ly = lightY - .52f * cy / box.Height;
            const float lightLength = std::max(.025f, std::sqrt(lx * lx + ly * ly));
            const PointF direction(lx / lightLength, ly / lightLength);
            const float toward = std::clamp(nx * direction.X + ny * direction.Y, -1.f, 1.f);
            BYTE* pixel = pixels + (static_cast<size_t>(y) * w + x) * 4;
            const float cover = std::clamp((d + .5f) * scale, 0.f, 1.f);
            const float hollow = reflectionBand(d - .32f * depth, .52f * depth);
            // Neutral absorption at the inside of the curve. Unknown content
            // remains live-composited and never gets an invented specular line.
            attenuate(pixel, cover * (.022f + .022f * std::max(0.f, -toward)) * hollow);
            if (t.backdrop && (source.sample || (outer && source.outside)))
                shadeBevel(pixel, source, !source.sample, PointF(origin.x + x + .5f, origin.y + y + .5f),
                           PointF(nx, ny), direction, toward, d / depth, depth * scale, cover);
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
    const Color shade[] = {color(cool, t.backdrop ? 148 : 255),
                           color(cool, t.backdrop ? 143 : 255),
                           color(neutral, t.backdrop ? 92 : 255)};
    const REAL stops[] = {0, 0.33f, 1};
    // On a layered HWND zero coverage outside the silhouette also defines
    // its hit-testable shape. Retain those zeros when the window is resized.
    g.Clear(t.backdrop ? Color(0, 0, 0, 0) : color(neutral));
    if (box.Width < 2 || box.Height < 2) return;
    GraphicsPath shape;
    roundedPath(shape, box, 21);
    LinearGradientBrush tint(PointF(0, 0), PointF(width, height * 0.07f), shade[0], shade[2]);
    tint.SetInterpolationColors(shade, stops, 3);
    tint.SetWrapMode(WrapModeTileFlipXY);
    g.SetCompositingMode(CompositingModeSourceOver);
    g.FillPath(&tint, &shape);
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
    const COLORREF tint = composer ? t.field : t.panel;
    const BYTE facingLight = composer ? 64 : 39;
    const BYTE awayFromLight = composer ? 50 : 25;
    LinearGradientBrush glass(PointF(box.X, box.Y), PointF(box.GetRight(), box.GetBottom()),
                              color(tint, t.backdrop ? facingLight : 255),
                              color(tint, t.backdrop ? awayFromLight : 255));
    glass.SetWrapMode(WrapModeTileFlipXY);
    g.FillPath(&glass, &outline);
    if (focused) {
        Pen focus(color(t.accent, 230), 2.f);
        focus.SetStartCap(LineCapRound);
        focus.SetEndCap(LineCapRound);
        const float x = box.X + std::min(14.f, box.Width * .2f), y = box.GetBottom() - 4.f;
        g.DrawLine(&focus, x, y, x + std::min(22.f, box.Width * .45f), y);
    }
}
} // namespace

void drawText(Graphics& g, const wchar_t* text, int length, const Font& font, const RectF& bounds,
              const StringFormat& format, COLORREF ink) {
    if (!text || !*text || length == 0 || bounds.Width <= 0 || bounds.Height <= 0) return;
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
        lensEdges(pixels, width, height, RectF(1, 1, w - 2, h - 2), 21, scale, light, true, t, source, origin);
        lensEdges(pixels, width, height, list, 18, scale, light, false, t, source, origin);
        lensEdges(pixels, width, height, composer, 20, scale, light, false, t, source, origin);
    }
}

} // namespace glass
