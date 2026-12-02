#pragma once

#include <windows.h>
#include <stdexcept>

// Drive the real popup with keys delivered only to the application's UI thread.
inline void selectWindowMode(HWND button, int index) {
    const HWND window = GetParent(button);
    const DWORD thread = GetWindowThreadProcessId(button, nullptr);
    auto menuActive = [&] {
        GUITHREADINFO info{sizeof(info)};
        return GetGUIThreadInfo(thread, &info) &&
               (info.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE));
    };
    auto waitForMenu = [&](bool open) {
        const auto until = GetTickCount64() + 3000;
        while (menuActive() != open) {
            if (GetTickCount64() >= until) throw std::runtime_error(open ? "window mode menu did not open" : "window mode menu did not close");
            Sleep(15);
        }
    };
    auto key = [&](WPARAM code) {
        if (!PostMessageW(window, WM_KEYDOWN, code, 1) ||
            !PostMessageW(window, WM_KEYUP, code, 0xC0000001)) {
            throw std::runtime_error("could not navigate the window mode menu");
        }
    };

    // A synchronous BM_CLICK would block while TrackPopupMenuEx runs its modal loop.
    if (!PostMessageW(button, BM_CLICK, 0, 0)) throw std::runtime_error("could not activate the mode button");
    waitForMenu(true);
    key(VK_HOME);
    for (int i = 0; i < index; ++i) key(VK_DOWN);
    key(VK_RETURN);
    waitForMenu(false);
}
