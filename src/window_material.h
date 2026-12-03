#pragma once

#include <windows.h>

namespace window_material {

inline bool personalizationEnabled(const wchar_t* name) {
    constexpr wchar_t key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    DWORD value = 0;
    DWORD bytes = sizeof(value);
    const LSTATUS status =
        RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes);
    // The default Windows app theme is light, with transparency effects enabled.
    return status == ERROR_SUCCESS ? value != 0
                                   : (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND);
}

inline bool prefersDark() { return !personalizationEnabled(L"AppsUseLightTheme"); }

// The per-pixel surface is presented with UpdateLayeredWindow and AC_SRC_ALPHA.
enum class Mode { Opaque, Layered };

inline bool setLayeredStyle(HWND hwnd, bool layered) {
    SetLastError(ERROR_SUCCESS);
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (!style && GetLastError() != ERROR_SUCCESS) return false;
    if (((style & WS_EX_LAYERED) != 0) == layered) return true;

    const LONG_PTR next = layered ? (style | WS_EX_LAYERED) : (style & ~WS_EX_LAYERED);
    SetLastError(ERROR_SUCCESS);
    return SetWindowLongPtrW(hwnd, GWL_EXSTYLE, next) || GetLastError() == ERROR_SUCCESS;
}

inline Mode apply(HWND hwnd, bool highContrast, bool forceOpaque = false) {
    const bool transparent = !highContrast && !forceOpaque && personalizationEnabled(L"EnableTransparency");
    if (setLayeredStyle(hwnd, transparent) && transparent) return Mode::Layered;
    return Mode::Opaque;
}

} // namespace window_material
