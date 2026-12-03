#define NOMINMAX
#include "glass_canvas.h"
#include "glass_text.h"
#include <objidl.h>
#include <gdiplus.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {
constexpr int width = 256, height = 320;
constexpr POINT origin{-1357, 217}; // A monitor to the left of the primary display.
constexpr glass::Layout layout{{24, 80, 232, 228}, {24, 246, 232, 300}, {}};
constexpr COLORREF blue = RGB(12, 37, 213), orange = RGB(235, 130, 15);

struct Stripes {
    mutable unsigned reads = 0;
    bool available = true, coverOrigin = false, cornerPatch = false;
    COLORREF stripe = blue, field = orange;
    static bool sample(const void* context, float screenX, float screenY, COLORREF& result) {
        const auto& scene = *static_cast<const Stripes*>(context);
        ++scene.reads;
        const float x = screenX - origin.x, y = screenY - origin.y;
        if (!scene.available || x < -12 || x >= width + 12 || y < -12 || y >= height + 12) return false;
        if (scene.coverOrigin && static_cast<int>(x) == 2 && static_cast<int>(y) == 54) return false;
        if (scene.cornerPatch)
            result = (x >= 9 && x < 17 && y >= 9 && y < 17) ? scene.field : scene.stripe;
        else
            result = static_cast<int>(x) % 24 < 4 ? scene.stripe : scene.field;
        return true;
    }
    static bool outside(const void* context, float, float, float, float, float offset, COLORREF& result) {
        const auto& scene = *static_cast<const Stripes*>(context);
        if (!scene.available) return false;
        result = offset < 1.f ? scene.stripe : scene.field;
        return true;
    }
};

using Frame = std::vector<BYTE>;
Frame render(const glass::Theme& theme, Stripes* source = nullptr, glass::Light light = {},
             bool exterior = false) {
    Frame pixels(width * height * 4);
    glass::BackdropSampler sampler;
    if (source) sampler = {source, exterior ? nullptr : Stripes::sample, exterior ? Stripes::outside : nullptr};
    glass::paint(pixels.data(), width, height, 96, theme, layout, false, nullptr, nullptr, light, sampler,
                 origin);
    return pixels;
}

const BYTE* pixel(const Frame& frame, POINT point) { return frame.data() + (point.y * width + point.x) * 4; }

// Compare the displayed color after compositing the PARGB surface over its
// undisplaced blue stripe. Copying that same blue into the rim cannot pass.
int displayedChannel(const BYTE* p, int channel, BYTE background) {
    return p[channel] + (255 - p[3]) * background / 255;
}

bool verifyTheme(bool systemDark) {
    const auto transparent = glass::theme(systemDark, false, true);
    const auto darkGlass = glass::theme(true, false, true);
    const auto solid = glass::theme(systemDark, false, false);
    const auto contrast = glass::theme(systemDark, true, true);
    const auto brightness = [](COLORREF c) { return (GetRValue(c) + GetGValue(c) + GetBValue(c)) / 3; };
    const bool ok = transparent.backdrop && transparent.dark && transparent.ink == darkGlass.ink &&
                    transparent.panel == darkGlass.panel && brightness(transparent.ink) >= 235 &&
                    brightness(transparent.panel) < 80 && !solid.backdrop && solid.dark == systemDark &&
                    (brightness(solid.ink) > brightness(solid.panel)) == systemDark &&
                    contrast.highContrast && !contrast.backdrop && contrast.ink == GetSysColor(COLOR_WINDOWTEXT) &&
                    contrast.panel == GetSysColor(COLOR_WINDOW) && contrast.selected == GetSysColor(COLOR_HIGHLIGHT);
    if (!ok) std::fprintf(stderr, "Unexpected palette for %s system theme\n", systemDark ? "dark" : "light");
    return ok;
}

bool verifyGlyphs(bool systemDark) {
    using namespace Gdiplus;
    const auto theme = glass::theme(systemDark, false, true);
    Stripes scene;
    const Frame base = render(theme, &scene);
    Frame expected = base, actual = base;
    // A single native draw defines exactly which pixels belong to the hinted glyphs,
    // including antialiasing and counters. The wide gap exposes a text-sized backing.
    const wchar_t label[] = L"08        42";
    Font font(FontFamily::GenericSansSerif(), 23.f, FontStyleBold, UnitPixel);
    const StringFormat* format = StringFormat::GenericTypographic();
    const RectF bounds(22.f, 92.f, 205.f, 48.f);
    auto draw = [&](Frame& pixels, bool production) {
        Bitmap image(width, height, width * 4, PixelFormat32bppPARGB, pixels.data());
        Graphics graphics(&image);
        graphics.SetPageUnit(UnitPixel);
        graphics.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        if (production) {
            glass::drawText(graphics, label, -1, font, bounds, *format, theme.ink);
        } else {
            SolidBrush brush(Color(255, GetRValue(theme.ink), GetGValue(theme.ink), GetBValue(theme.ink)));
            if (graphics.DrawString(label, -1, &font, bounds, format, &brush) != Ok) return false;
        }
        graphics.Flush(FlushIntentionSync);
        return true;
    };
    if (!draw(expected, false) || !draw(actual, true)) return false;
    unsigned inkPixels = 0, changedBackground = 0, wrongInk = 0;
    for (size_t i = 0; i < base.size(); i += 4) {
        const bool glyph = std::memcmp(base.data() + i, expected.data() + i, 4) != 0;
        if (glyph) ++inkPixels;
        if (std::memcmp(expected.data() + i, actual.data() + i, 4)) {
            if (glyph) ++wrongInk;
            else ++changedBackground;
        }
    }
    std::printf("%s theme: %u glyph pixels, %u changed background pixels, %u mismatched glyph pixels\n",
                systemDark ? "Dark" : "Light", inkPixels, changedBackground, wrongInk);
    return inkPixels > 0 && changedBackground == 0 && wrongInk == 0;
}

bool verifyEnvironmentalLight() {
    const auto clear = glass::theme(false, false, true);
    const Frame flat = render(clear);
    // On black all three channels are the premultiplied glass dye itself.
    // Only neutral absorption is possible without any environmental gradient.
    for (size_t i = 0; i < flat.size(); i += 4) {
        if (flat[i] > 37 || flat[i + 1] > 29 || flat[i + 2] > 19) {
            std::fputs("Unsampled glass painted a bright outline on black\n", stderr);
            return false;
        }
    }
    Frame focused(flat.size());
    glass::paint(focused.data(), width, height, 96, clear, layout, true);
    unsigned focusPixels = 0;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (!std::memcmp(pixel(flat, {x, y}), pixel(focused, {x, y}), 4)) continue;
            ++focusPixels;
            if (y < layout.composer.bottom - 10 || y >= layout.composer.bottom ||
                x < layout.composer.left + 5 || x >= width / 2) {
                std::fputs("Input focus redrew the outline instead of its local indicator\n", stderr);
                return false;
            }
        }
    }
    if (!focusPixels) {
        std::fputs("The focused input had no visual cue\n", stderr);
        return false;
    }
    Stripes scene;
    for (const COLORREF solid : {RGB(0, 0, 0), RGB(255, 255, 255), RGB(10, 170, 185)}) {
        scene.stripe = scene.field = solid;
        if (flat != render(clear, &scene) || flat != render(clear, &scene, {}, true)) {
            std::fputs("A uniform environment added a reflected stripe\n", stderr);
            return false;
        }
    }
    scene.stripe = blue;
    scene.field = orange;
    const Frame amber = render(clear, &scene);
    const Frame exterior = render(clear, &scene, {}, true);
    scene.field = RGB(14, 218, 88);
    const Frame green = render(clear, &scene);
    for (const POINT rim : {POINT{2, 54}, POINT{25, 150}, POINT{25, 274}}) {
        const BYTE* former = pixel(amber, rim);
        const BYTE* current = pixel(green, rim);
        if (former[2] - current[2] < 22 || current[1] - former[1] < 8) {
            std::fputs("The same bevel pixel did not follow the changing scene\n", stderr);
            return false;
        }
        const bool changed = std::memcmp(pixel(flat, rim), pixel(exterior, rim), 4) != 0;
        if (changed != (rim.x == 2)) {
            std::fputs("Exterior illumination leaked off the outer shell or was missing there\n", stderr);
            return false;
        }
    }
    // A moving light must change the reflected scene color at one fixed pixel.
    // Subtract the no-source response to isolate the reflection from neutral shading.
    const glass::Light lights[] = {{0.f, .5f}, {1.f, .5f}};
    int reflection[2]{};
    for (int i = 0; i < 2; ++i) {
        const Frame lit = render(clear, &scene, lights[i]), bare = render(clear, nullptr, lights[i]);
        const POINT point{1, height / 2};
        reflection[i] = displayedChannel(pixel(lit, point), 0, GetBValue(blue)) -
                        displayedChannel(pixel(bare, point), 0, GetBValue(blue));
    }
    if (std::abs(reflection[0] - reflection[1]) < 4) {
        std::fprintf(stderr, "Reflectance was insensitive to light direction (%d, %d)\n", reflection[0],
                     reflection[1]);
        return false;
    }
    // Only a diagonal ray from this rounded corner can reach the colored patch.
    scene.cornerPatch = true;
    const Frame corner = render(clear, &scene);
    const POINT point{7, 7};
    if (displayedChannel(pixel(corner, point), 1, GetGValue(blue)) -
            displayedChannel(pixel(flat, point), 1, GetGValue(blue)) <
        15) {
        std::fputs("The round corner did not refract along its diagonal normal\n", stderr);
        return false;
    }
    return true;
}

bool verify() {
    const auto clear = glass::theme(false, false, true);
    const Frame flat = render(clear);
    Stripes scene;
    const Frame lens = render(clear, &scene);
    for (const POINT rim : {POINT{2, 54}, POINT{25, 150}, POINT{25, 274}}) {
        const BYTE* before = pixel(flat, rim);
        const BYTE* after = pixel(lens, rim);
        if (displayedChannel(after, 2, GetRValue(blue)) - displayedChannel(before, 2, GetRValue(blue)) < 20 ||
            displayedChannel(before, 0, GetBValue(blue)) - displayedChannel(after, 0, GetBValue(blue)) < 20) {
            std::fprintf(stderr, "No neighboring orange stripe refracted at (%ld, %ld)\n", rim.x, rim.y);
            return false;
        }
    }
    for (const POINT center : {POINT{150, 40}, POINT{150, 150}, POINT{150, 274}}) {
        const BYTE* expected = pixel(flat, center);
        if (std::memcmp(expected, pixel(lens, center), 4) || expected[3] >= 160) {
            std::fputs("Clear center changed or became opaque\n", stderr);
            return false;
        }
    }
    scene.coverOrigin = true;
    const Frame occluded = render(clear, &scene);
    if (std::memcmp(pixel(flat, {2, 54}), pixel(occluded, {2, 54}), 4)) {
        std::fputs("Refraction covered up an object at the original pixel\n", stderr);
        return false;
    }
    scene.available = false;
    if (render(clear, &scene) != flat) {
        std::fputs("An unavailable wallpaper sample changed the rim\n", stderr);
        return false;
    }
    scene.reads = 0;
    render(glass::theme(false, false, false), &scene);
    render(glass::theme(false, true, true), &scene);
    if (scene.reads != 0) std::fputs("Opaque or high-contrast material sampled the wallpaper\n", stderr);
    return scene.reads == 0;
}
} // namespace

int main() {
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return 1;
    bool passed = verify() && verifyEnvironmentalLight();
    for (bool systemDark : {false, true}) {
        const bool palette = verifyTheme(systemDark);
        const bool glyphs = verifyGlyphs(systemDark);
        passed = passed && palette && glyphs;
    }
    Gdiplus::GdiplusShutdown(token);
    return passed ? 0 : 1;
}
