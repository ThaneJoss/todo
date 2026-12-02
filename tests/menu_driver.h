#pragma once

#include <windows.h>
#include <oleacc.h>
#include <cwchar>
#include <stdexcept>

namespace menu_test {
inline BOOL CALLBACK findPopup(HWND hwnd, LPARAM result) {
    wchar_t name[32]{};
    GetClassNameW(hwnd, name, 32);
    if (!IsWindowVisible(hwnd) || wcscmp(name, L"#32768") != 0) return TRUE;
    *reinterpret_cast<HWND*>(result) = hwnd;
    return FALSE;
}

inline bool active(DWORD thread) {
    GUITHREADINFO info{sizeof(info)};
    return GetGUIThreadInfo(thread, &info) && (info.flags & (GUI_INMENUMODE | GUI_POPUPMENUMODE));
}

inline bool waitClosed(DWORD thread, int milliseconds) {
    const auto until = GetTickCount64() + milliseconds;
    while (active(thread) && GetTickCount64() < until) Sleep(10);
    return !active(thread);
}

inline bool invokeNamedItem(HWND popup, int index, const wchar_t* expected, RECT& bounds) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool invoked = false;
    IAccessible* menu = nullptr;
    if (SUCCEEDED(AccessibleObjectFromWindow(popup, OBJID_CLIENT, __uuidof(IAccessible),
                                             reinterpret_cast<void**>(&menu)))) {
        VARIANT child{};
        child.vt = VT_I4;
        child.lVal = index + 1;
        BSTR name = nullptr;
        if (SUCCEEDED(menu->get_accName(child, &name)) && name && wcscmp(name, expected) == 0) {
            LONG x, y, width, height;
            if (SUCCEEDED(menu->accLocation(&x, &y, &width, &height, child)) && width > 0 && height > 0) {
                bounds = {x, y, x + width, y + height};
            }
            invoked = menu->accDoDefaultAction(child) == S_OK;
        }
        SysFreeString(name);
        menu->Release();
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return invoked;
}

inline bool clickItemOnRunner(HWND popup, RECT bounds) {
    // Only the disposable hosted desktop may receive pointer input. The destination
    // was identified by accessible menu item name and must still be this exact popup.
    wchar_t environment[32]{};
    GetEnvironmentVariableW(L"RUNNER_ENVIRONMENT", environment, 32);
    if (wcscmp(environment, L"github-hosted") != 0 || IsRectEmpty(&bounds)) return false;
    const POINT target{(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2};
    POINT original{};
    if (WindowFromPoint(target) != popup || !GetCursorPos(&original) || !SetCursorPos(target.x, target.y)) return false;
    INPUT buttons[2]{};
    buttons[0].type = buttons[1].type = INPUT_MOUSE;
    buttons[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    buttons[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    const bool clicked = WindowFromPoint(target) == popup && SendInput(2, buttons, sizeof(INPUT)) == 2;
    if (clicked) waitClosed(GetWindowThreadProcessId(popup, nullptr), 600);
    SetCursorPos(original.x, original.y);
    return clicked;
}
} // namespace menu_test

inline void selectWindowMode(HWND button, int index) {
    static constexpr const wchar_t* names[] = {L"普通窗口", L"嵌入桌面", L"置顶"};
    if (index < 0 || index > 2) throw std::runtime_error("unknown mode in UI test");
    const DWORD thread = GetWindowThreadProcessId(button, nullptr);
    // BM_CLICK must be posted: TrackPopupMenuEx enters a nested modal loop.
    if (!PostMessageW(button, BM_CLICK, 0, 0)) throw std::runtime_error("could not activate the mode button");
    HWND popup = nullptr;
    const auto until = GetTickCount64() + 3000;
    do {
        EnumThreadWindows(thread, menu_test::findPopup, reinterpret_cast<LPARAM>(&popup));
        if (popup && menu_test::active(thread)) break;
        Sleep(10);
    } while (GetTickCount64() < until);
    if (!popup || !menu_test::active(thread)) throw std::runtime_error("native popup did not open on the widget's UI thread");

    RECT bounds{};
    if (menu_test::invokeNamedItem(popup, index, names[index], bounds) && menu_test::waitClosed(thread, 500)) return;
    if (menu_test::clickItemOnRunner(popup, bounds) && menu_test::waitClosed(thread, 500)) return;

    // Wine's generic MSAA popup exposes no children. Route input to the actual
    // popup HWND, where the native modal loop consumes it, never the parent.
    const auto key = [&](WPARAM code) {
        const LPARAM scan = static_cast<LPARAM>(MapVirtualKeyW(static_cast<UINT>(code), MAPVK_VK_TO_VSC)) << 16;
        if (!PostMessageW(popup, WM_KEYDOWN, code, scan | 1) ||
            !PostMessageW(popup, WM_KEYUP, code, scan | 0xC0000001))
            throw std::runtime_error("could not send a key to the native popup menu");
    };
    key(VK_HOME);
    for (int i = 0; i < index; ++i) key(VK_DOWN);
    key(VK_RETURN);
    if (!menu_test::waitClosed(thread, 3000)) throw std::runtime_error("native popup did not finish selection");
}
