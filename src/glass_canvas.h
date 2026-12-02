#pragma once

#include <windows.h>

namespace Gdiplus {
class Graphics;
}

namespace glass {
struct Theme {
    bool dark, highContrast, backdrop;
    COLORREF ink, muted, accent, panel, field, selected, edge;
};

Theme theme(bool dark, bool highContrast, bool backdrop);

struct Layout {
    RECT listCard, composer, inputBox, progress;
};

// The caller owns a top-down 32-bit DIB. Layout is in client pixels, and
// foreground receives a graphics context working in 96-DPI logical units.
void paint(BYTE* pixels, int width, int height, int dpi, const Theme& colors, const Layout& layout,
           bool inputFocused, void (*foreground)(Gdiplus::Graphics&, void*) = nullptr, void* context = nullptr);
// Pixels start at the clipped subrectangle. Stride still belongs to the DIB.
void paintProgress(BYTE* pixels, int width, int height, int stride, RECT track, const Theme& colors,
                   float progress);
}
