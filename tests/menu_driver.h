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

inline constexpr const wchar_t* modeNames[] = {L"普通窗口", L"嵌入桌面", L"置顶"};

inline HWND waitPopup(HWND target, int milliseconds = 1800) {
    const DWORD thread = GetWindowThreadProcessId(target, nullptr);
    const auto until = GetTickCount64() + milliseconds;
    do {
        HWND popup = nullptr;
        EnumThreadWindows(thread, findPopup, reinterpret_cast<LPARAM>(&popup));
        if (popup && active(thread)) return popup;
        Sleep(10);
    } while (GetTickCount64() < until);
    return nullptr;
}

inline HWND open(HWND target, POINT client, int milliseconds = 1800) {
    const LPARAM pos = MAKELPARAM(client.x, client.y);
    // The release can enter a modal TrackPopupMenuEx loop in the target.
    if (!PostMessageW(target, WM_RBUTTONDOWN, MK_RBUTTON, pos) || !PostMessageW(target, WM_RBUTTONUP, 0, pos))
        throw std::runtime_error("could not post a right click to the widget");
    return waitPopup(target, milliseconds);
}

inline HMENU popupMenu(HWND popup) {
    DWORD_PTR result = 0;
    if (!popup || !SendMessageTimeoutW(popup, MN_GETHMENU, 0, 0, SMTO_ABORTIFHUNG, 500, &result))
        return nullptr;
    return reinterpret_cast<HMENU>(result);
}

// Wine's menu handles are process-local and its generic MSAA popup can expose
// zero children. Callers check the actual window mode after invoking the item.
inline constexpr int unknownMode = -2;

struct AccessibleMenu {
    explicit AccessibleMenu(HWND popup) : apartment(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)) {
        AccessibleObjectFromWindow(popup, OBJID_CLIENT, __uuidof(IAccessible),
                                   reinterpret_cast<void**>(&object));
    }
    ~AccessibleMenu() {
        if (object) object->Release();
        if (SUCCEEDED(apartment)) CoUninitialize();
    }
    bool named(const VARIANT& child, const wchar_t* expected) const {
        BSTR name = nullptr;
        const bool match =
            object && SUCCEEDED(object->get_accName(child, &name)) && name && wcscmp(name, expected) == 0;
        SysFreeString(name);
        return match;
    }
    HRESULT apartment;
    IAccessible* object{};
};

inline int accessibleMode(HWND popup) {
    AccessibleMenu menu(popup);
    long count = 0;
    if (!menu.object || FAILED(menu.object->get_accChildCount(&count)) || count == 0)
        return GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") ? unknownMode : -1;
    if (count != 3) return -1;
    int selected = -1;
    for (int i = 0; i < 3; ++i) {
        VARIANT item{}, state{};
        item.vt = VT_I4;
        item.lVal = i + 1;
        const bool readable = menu.named(item, modeNames[i]) &&
                              SUCCEEDED(menu.object->get_accState(item, &state)) && state.vt == VT_I4;
        const bool checked = readable && (state.lVal & STATE_SYSTEM_CHECKED);
        VariantClear(&state);
        if (!readable || (checked && selected >= 0)) return -1;
        if (checked) selected = i;
    }
    return selected;
}

inline int checkedMode(HWND popup) {
    HMENU menu = popupMenu(popup);
    if (!popup) return -1;
    const int count = menu ? GetMenuItemCount(menu) : -1;
    if (count < 0) return accessibleMode(popup);
    if (count != 3) return -1;
    int selected = -1;
    for (int i = 0; i < 3; ++i) {
        wchar_t text[32]{};
        MENUITEMINFOW item{sizeof(item)};
        item.fMask = MIIM_ID | MIIM_FTYPE | MIIM_STATE | MIIM_STRING;
        item.dwTypeData = text;
        item.cch = 32;
        if (!GetMenuItemInfoW(menu, i, TRUE, &item) || item.wID != static_cast<UINT>(i + 1) ||
            wcscmp(text, modeNames[i]) != 0)
            return -1;
        if (item.fState & MFS_CHECKED) {
            if (selected >= 0 || !(item.fType & MFT_RADIOCHECK)) return -1;
            selected = i;
        }
    }
    return selected;
}

inline bool isEditMenu(HWND popup) {
    HMENU menu = popupMenu(popup);
    return menu && GetMenuState(menu, WM_CUT, MF_BYCOMMAND) != UINT(-1) &&
           GetMenuState(menu, WM_COPY, MF_BYCOMMAND) != UINT(-1) &&
           GetMenuState(menu, WM_PASTE, MF_BYCOMMAND) != UINT(-1);
}

inline void pressMenuKey(HWND popup, WPARAM code) {
    const LPARAM scan = static_cast<LPARAM>(MapVirtualKeyW(static_cast<UINT>(code), MAPVK_VK_TO_VSC)) << 16;
    if (!PostMessageW(popup, WM_KEYDOWN, code, scan | 1) ||
        !PostMessageW(popup, WM_KEYUP, code, scan | 0xC0000001))
        throw std::runtime_error("could not send a key to the native popup menu");
}

inline void dismiss(HWND popup) {
    if (!popup) throw std::runtime_error("missing popup to dismiss");
    const DWORD thread = GetWindowThreadProcessId(popup, nullptr);
    pressMenuKey(popup, VK_ESCAPE);
    if (!waitClosed(thread, 2000)) throw std::runtime_error("popup did not dismiss on Escape");
}

inline bool invokeNamedItem(HWND popup, int index, const wchar_t* expected, RECT& bounds) {
    AccessibleMenu menu(popup);
    VARIANT child{};
    child.vt = VT_I4;
    child.lVal = index + 1;
    if (!menu.named(child, expected)) return false;
    LONG x, y, width, height;
    if (SUCCEEDED(menu.object->accLocation(&x, &y, &width, &height, child)) && width > 0 && height > 0)
        bounds = {x, y, x + width, y + height};
    return menu.object->accDoDefaultAction(child) == S_OK;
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

inline void chooseMode(HWND popup, int index) {
    if (index < 0 || index > 2) throw std::runtime_error("unknown mode in UI test");
    if (checkedMode(popup) == -1) throw std::runtime_error("right click did not open the window mode menu");
    const DWORD thread = GetWindowThreadProcessId(popup, nullptr);
    RECT bounds{};
    if (invokeNamedItem(popup, index, modeNames[index], bounds) && waitClosed(thread, 500)) return;
    if (clickItemOnRunner(popup, bounds) && waitClosed(thread, 500)) return;

    // Wine's generic MSAA popup exposes no children. Route input to the actual
    // popup HWND, where the native modal loop consumes it, never the parent.
    pressMenuKey(popup, VK_HOME);
    for (int i = 0; i < index; ++i) pressMenuKey(popup, VK_DOWN);
    pressMenuKey(popup, VK_RETURN);
    if (!waitClosed(thread, 3000)) throw std::runtime_error("native popup did not finish selection");
}
} // namespace menu_test

inline void selectWindowMode(HWND window, int index) {
    const UINT dpi = GetDpiForWindow(window);
    const POINT point{MulDiv(20, dpi, 96), MulDiv(12, dpi, 96)};
    menu_test::chooseMode(menu_test::open(window, point), index);
}
