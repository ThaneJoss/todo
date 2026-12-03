#pragma once

#include <windows.h>

namespace Gdiplus {
class Graphics;
}

namespace glass {
struct Theme {
    // Backdrop means the presenter composites the PARGB surface with content
    // behind the window. It applies to both DWM and layered windows.
    bool dark, highContrast, backdrop;
    COLORREF ink, muted, accent, panel, field, selected, edge;
};

Theme theme(bool dark, bool highContrast, bool backdrop);

struct Layout {
    RECT listCard, composer, inputBox;
};

struct Light {
    float x = 0.24f, y = 0.12f;
};

struct BackdropSampler {
    const void* context = nullptr;
    // Physical virtual-screen coordinates at pixel centers. Return false
    // wherever the provider cannot identify what is actually behind the widget.
    bool (*sample)(const void* context, float screenX, float screenY, COLORREF& result) = nullptr;
    // Sample the visible environment just outside the outer shell along its
    // outward normal. Offset is additional distance in screen pixels.
    bool (*outside)(const void* context, float screenX, float screenY, float nx, float ny,
                    float offset, COLORREF& result) = nullptr;
};

// The caller owns a top-down 32-bit DIB. Layout is in client pixels, and
// foreground receives a graphics context working in 96-DPI logical units.
void paint(BYTE* pixels, int width, int height, int dpi, const Theme& colors, const Layout& layout,
           bool inputFocused, void (*foreground)(Gdiplus::Graphics&, void*) = nullptr, void* context = nullptr,
           Light light = {}, BackdropSampler backdrop = {}, POINT clientScreenOrigin = {});
}
