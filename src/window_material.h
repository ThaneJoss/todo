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
    return status == ERROR_SUCCESS ? value != 0
                                   : (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND);
}

inline bool prefersDark() { return !personalizationEnabled(L"AppsUseLightTheme"); }

// Acrylic uses the redirected HWND. Layered is presented with UpdateLayeredWindow
// and AC_SRC_ALPHA. Never use SetLayeredWindowAttributes on that same surface.
enum class Mode { Opaque, Acrylic, Layered };

inline bool setLayeredStyle(HWND hwnd, bool layered) {
    SetLastError(ERROR_SUCCESS);
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (!style && GetLastError() != ERROR_SUCCESS) return false;
    if (((style & WS_EX_LAYERED) != 0) == layered) return true;

    const LONG_PTR next = layered ? (style | WS_EX_LAYERED) : (style & ~WS_EX_LAYERED);
    SetLastError(ERROR_SUCCESS);
    return SetWindowLongPtrW(hwnd, GWL_EXSTYLE, next) || GetLastError() == ERROR_SUCCESS;
}

inline bool supportsRedirectedAlpha() {
    // The application manifest declares Windows 10/11 compatibility. The build
    // check avoids tearing down an active layered surface to probe older systems.
    OSVERSIONINFOEXW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    version.dwBuildNumber = 26100;
    return VerifyVersionInfoW(&version, VER_BUILDNUMBER,
                              VerSetConditionMask(0, VER_BUILDNUMBER, VER_GREATER_EQUAL)) != FALSE;
}

// When Desktop Acrylic would be substituted with an opaque system color, use
// the widget's own per-pixel surface so the desktop remains visible behind it.
inline Mode apply(HWND hwnd, bool highContrast, bool forceOpaque = false) {
    const bool transparent = !highContrast && !forceOpaque && personalizationEnabled(L"EnableTransparency");
    BOOL composition = FALSE;
    if (SUCCEEDED(DwmIsCompositionEnabled(&composition)) && composition) {
        const BOOL dark = !highContrast && prefersDark();
        DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
        const DWM_WINDOW_CORNER_PREFERENCE corners = highContrast ? DWMWCP_DEFAULT : DWMWCP_ROUND;
        DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));

        // DWMWA_REDIRECTIONBITMAP_ALPHA is missing from the 22H2 SDK headers.
        constexpr DWORD redirectionBitmapAlpha = 39;
        static const bool supportsAlpha = supportsRedirectedAlpha();
        // A compositor can decline acrylic even on a supported build. Retry on
        // the next activation / policy change, not on every settings broadcast.
        static thread_local HWND failedAcrylicWindow = nullptr;
        SYSTEM_POWER_STATUS power{};
        const bool eligible = transparent && supportsAlpha && GetForegroundWindow() == hwnd &&
                              !GetSystemMetrics(SM_REMOTESESSION) && GetSystemPowerStatus(&power) &&
                              !power.SystemStatusFlag;
        if (!eligible && failedAcrylicWindow == hwnd) failedAcrylicWindow = nullptr;
        if (eligible && failedAcrylicWindow != hwnd && setLayeredStyle(hwnd, false)) {
            constexpr BOOL usePixelAlpha = TRUE;
            constexpr DWM_SYSTEMBACKDROP_TYPE acrylic = DWMSBT_TRANSIENTWINDOW;
            DWM_SYSTEMBACKDROP_TYPE active = DWMSBT_NONE;
            constexpr MARGINS fullClient = {-1, -1, -1, -1};
            if (SUCCEEDED(DwmSetWindowAttribute(hwnd, redirectionBitmapAlpha, &usePixelAlpha,
                                                sizeof(usePixelAlpha))) &&
                SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &acrylic, sizeof(acrylic))) &&
                SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &active, sizeof(active))) &&
                active == acrylic && SUCCEEDED(DwmExtendFrameIntoClientArea(hwnd, &fullClient))) {
                return Mode::Acrylic;
            }
            failedAcrylicWindow = hwnd;
        }

        constexpr DWM_SYSTEMBACKDROP_TYPE none = DWMSBT_NONE;
        constexpr BOOL usePixelAlpha = FALSE;
        constexpr MARGINS noExtension{};
        if (supportsAlpha)
            DwmSetWindowAttribute(hwnd, redirectionBitmapAlpha, &usePixelAlpha, sizeof(usePixelAlpha));
        DwmSetWindowAttribute(hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &none, sizeof(none));
        DwmExtendFrameIntoClientArea(hwnd, &noExtension);
    }
    if (setLayeredStyle(hwnd, transparent) && transparent) return Mode::Layered;
    return Mode::Opaque;
}

} // namespace window_material
