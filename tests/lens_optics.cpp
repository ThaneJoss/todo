#define NOMINMAX
#include "glass_canvas.h"
#include <objidl.h>
#include <gdiplus.h>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
constexpr int width = 256, height = 320;
constexpr POINT origin{-1357, 217}; // A monitor to the left of the primary display.
constexpr glass::Layout layout{{24, 80, 232, 228}, {24, 246, 232, 300}, {}, {}};
constexpr COLORREF blue = RGB(12, 37, 213), orange = RGB(235, 130, 15);

struct Stripes {
    mutable unsigned reads = 0;
    bool available = true, coverOrigin = false;
    static bool sample(const void* context, float screenX, float screenY, COLORREF& result) {
        const auto& scene = *static_cast<const Stripes*>(context);
        ++scene.reads;
        const float x = screenX - origin.x, y = screenY - origin.y;
        if (!scene.available || x < 0 || x >= width || y < 0 || y >= height) return false;
        if (scene.coverOrigin && static_cast<int>(x) == 2 && static_cast<int>(y) == 54) return false;
        result = static_cast<int>(x) % 24 < 4 ? blue : orange;
        return true;
    }
};

using Frame = std::vector<BYTE>;
Frame render(const glass::Theme& theme, Stripes* source = nullptr) {
    Frame pixels(width * height * 4);
    glass::BackdropSampler sampler;
    if (source) sampler = {source, Stripes::sample};
    glass::paint(pixels.data(), width, height, 96, theme, layout, false, nullptr, nullptr, {}, sampler, origin);
    return pixels;
}

const BYTE* pixel(const Frame& frame, POINT point) { return frame.data() + (point.y * width + point.x) * 4; }

// Compare the displayed color after compositing the PARGB surface over its
// undisplaced blue stripe. Copying that same blue into the rim cannot pass.
int displayedChannel(const BYTE* p, int channel, BYTE background) {
    return p[channel] + (255 - p[3]) * background / 255;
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
    const bool passed = verify();
    Gdiplus::GdiplusShutdown(token);
    return passed ? 0 : 1;
}
