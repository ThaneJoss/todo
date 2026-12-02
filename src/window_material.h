#pragma once

#include <windows.h>
#include <dwmapi.h>

namespace window_material {

inline bool personalizationEnabled(const wchar_t* name) {
    constexpr wchar_t key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    DWORD value = 0;
    DWORD bytes = sizeof(value);
    const LSTATUS status =
        RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes);
    // The default Windows app theme is light, with transparency effects enabled.
    return status == ERROR_SUCCESS ? value != 0 : status == ERROR_FILE_NOT_FOUND;
}

inline bool prefersDark() { return !personalizationEnabled(L"AppsUseLightTheme"); }

// A native EDIT uses GDI, including for the selection, IME and caret. Give
// that control its own opaque redirected surface when the parent uses alpha.
inline bool setEditSurface(HWND edit, bool layered) {
    if (!edit) return !layered;
    const LONG_PTR style = GetWindowLongPtrW(edit, GWL_EXSTYLE);
    const bool wasLayered = (style & WS_EX_LAYERED) != 0;
    if (wasLayered != layered) {
        SetLastError(ERROR_SUCCESS);
        const LONG_PTR next = layered ? (style | WS_EX_LAYERED) : (style & ~WS_EX_LAYERED);
        if (!SetWindowLongPtrW(edit, GWL_EXSTYLE, next) && GetLastError() != ERROR_SUCCESS) return false;
    }
    return !layered || SetLayeredWindowAttributes(edit, 0, 255, LWA_ALPHA);
}

// Reapply after theme, accessibility or DWM composition changes. A false return
// tells the painter to fill the entire client surface with the software palette.
inline bool apply(HWND hwnd, bool highContrast, HWND edit) {
    // DWMWA_REDIRECTIONBITMAP_ALPHA is available since Windows build 26100.
    // Use its ABI value to also compile against the Windows 11 22H2 SDK.
    constexpr DWORD redirectionBitmapAlpha = 39;
    BOOL composition = FALSE;
    if (FAILED(DwmIsCompositionEnabled(&composition)) || !composition) {
        setEditSurface(edit, false);
        return false;
    }

    const BOOL dark = !highContrast && prefersDark();
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    const DWM_WINDOW_CORNER_PREFERENCE corners = highContrast ? DWMWCP_DEFAULT : DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));

    // A successful setter alone need not mean the compositor implements the
    // effect. Confirm that the selected material can be read back as well.
    if (!highContrast && personalizationEnabled(L"EnableTransparency")) {
        constexpr DWM_SYSTEMBACKDROP_TYPE acrylic = DWMSBT_TRANSIENTWINDOW;
        DWM_SYSTEMBACKDROP_TYPE active = DWMSBT_NONE;
        constexpr MARGINS fullClient = {-1, -1, -1, -1};
        constexpr BOOL usePixelAlpha = TRUE;
        // 22H2/23H2 support acrylic but cannot opt a GDI redirection bitmap
        // into premultiplied alpha. These builds use the opaque software theme.
        if (SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &acrylic, sizeof(acrylic))) &&
            SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &active, sizeof(active))) &&
            active == acrylic &&
            SUCCEEDED(
                DwmSetWindowAttribute(hwnd, redirectionBitmapAlpha, &usePixelAlpha, sizeof(usePixelAlpha))) &&
            SUCCEEDED(DwmExtendFrameIntoClientArea(hwnd, &fullClient)) && setEditSurface(edit, true)) {
            return true;
        }
    }

    constexpr DWM_SYSTEMBACKDROP_TYPE none = DWMSBT_NONE;
    constexpr MARGINS noExtension = {};
    constexpr BOOL usePixelAlpha = FALSE;
    DwmSetWindowAttribute(hwnd, redirectionBitmapAlpha, &usePixelAlpha, sizeof(usePixelAlpha));
    DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &none, sizeof(none));
    DwmExtendFrameIntoClientArea(hwnd, &noExtension);
    setEditSurface(edit, false);
    return false;
}

} // namespace window_material
