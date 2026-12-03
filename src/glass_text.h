#pragma once

#include "glass_canvas.h"

namespace Gdiplus {
class Font;
class RectF;
class StringFormat;
}

namespace glass {
void drawText(Gdiplus::Graphics& g, const wchar_t* text, int length, const Gdiplus::Font& font,
              const Gdiplus::RectF& bounds, const Gdiplus::StringFormat& format, COLORREF ink);
}
