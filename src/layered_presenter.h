#pragma once
#include <windows.h>

class WidgetSurface;

class LayeredPresenter {
public:
    LayeredPresenter() = default;
    LayeredPresenter(const LayeredPresenter&) = delete;
    LayeredPresenter& operator=(const LayeredPresenter&) = delete;
    ~LayeredPresenter();

    bool present(HWND root, WidgetSurface& surface, HWND input, HWND list, bool caretOn);
    void release();

private:
    HDC dc_{};
    HBITMAP dib_{};
    HGDIOBJ previous_{};
    BYTE* pixels_{};
    SIZE size_{};

    bool resize(int width, int height);
};
