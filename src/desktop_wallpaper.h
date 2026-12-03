#pragma once

#include "glass_canvas.h"
#include <vector>

namespace glass {

class DesktopWallpaper {
public:
    void invalidate();
    void invalidateIcons();
    // Call on layout, wallpaper or window-order changes. Bounds are physical
    // virtual-screen pixels. A true result means a cached frame needs repainting.
    bool update(HWND widget, bool embedded, const RECT& clientOnScreen);
    BackdropSampler sampler() const;

private:
    bool load(const RECT& monitor);
    bool decode(const wchar_t* path, int position, const RECT& monitor);
    static bool sample(const void* context, float x, float y, COLORREF& result);

    RECT monitor_{}, bounds_{}, checkedArea_{};
    bool dirty_ = true, usable_ = false, iconsDirty_ = true, iconsKnown_ = false;
    HWND icons_{};
    std::vector<RECT> iconRects_, blocked_;
    std::vector<DWORD> pixels_;
    UINT width_ = 0, height_ = 0;
    double left_ = 0, top_ = 0, displayWidth_ = 0, displayHeight_ = 0;
    COLORREF background_ = 0;
};

} // namespace glass
