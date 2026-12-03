#pragma once

#include "glass_canvas.h"
#include <memory>

namespace glass {

class LiveBackdrop {
public:
    LiveBackdrop();
    ~LiveBackdrop();
    LiveBackdrop(const LiveBackdrop&) = delete;
    LiveBackdrop& operator=(const LiveBackdrop&) = delete;

    // Physical virtual-screen coordinates. Refresh while visible, including when
    // stationary, so a video or a scrolling window can change the edge.
    bool update(HWND widget, const RECT& clientOnScreen, int dpi);
    bool clear();
    BackdropSampler sampler(BackdropSampler exact = {});

private:
    struct Frame;
    std::unique_ptr<Frame> frame_;
    BackdropSampler exact_{};
    static bool exact(const void*, float, float, COLORREF&);
    static bool outside(const void*, float, float, float, float, float, COLORREF&);
};

} // namespace glass
