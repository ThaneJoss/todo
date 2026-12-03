#pragma once

#include "glass_canvas.h"

namespace Gdiplus {
class Font;
class RectF;
class StringFormat;
}

namespace glass {
// "dip" is one logical pixel in the current Graphics coordinate space.
void drawLegibleText(Gdiplus::Graphics& g, const wchar_t* text, int length, const Gdiplus::Font& font,
                     const Gdiplus::RectF& bounds, const Gdiplus::StringFormat& format, COLORREF ink,
                     const Theme& theme, float dip = 1.f);
}
