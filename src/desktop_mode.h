#pragma once
#include <windows.h>
#include <string>

namespace desktop_mode {

inline HWND IconListUnder(HWND host) {
    if (!host) return nullptr;
    HWND view = FindWindowExW(host, nullptr, L"SHELLDLL_DefView", nullptr);
    return view ? FindWindowExW(view, nullptr, L"SysListView32", nullptr) : nullptr;
}

inline HWND DesktopIcons() {
    if (HWND list = IconListUnder(FindWindowW(L"Progman", nullptr))) return list;
    HWND worker = nullptr;
    while ((worker = FindWindowExW(nullptr, worker, L"WorkerW", nullptr)) != nullptr) {
        if (HWND list = IconListUnder(worker)) return list;
    }
    return nullptr;
}

inline bool ReadTopmost(HWND widget, bool& enabled, std::wstring& error) {
    SetLastError(ERROR_SUCCESS);
    LONG_PTR style = GetWindowLongPtrW(widget, GWL_EXSTYLE);
    DWORD code = GetLastError();
    if (!style && code != ERROR_SUCCESS) {
        error = L"无法读取窗口样式，Windows 错误 " + std::to_wstring(code);
        return false;
    }
    enabled = (style & WS_EX_TOPMOST) != 0;
    return true;
}

inline bool SetTopmost(HWND widget, bool enabled, std::wstring& error) {
    bool current;
    if (!ReadTopmost(widget, current, error)) return false;
    if (current == enabled) return true;

    constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (!SetWindowPos(widget, enabled ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, flags)) {
        const DWORD code = GetLastError();
        error = L"无法更新置顶状态，Windows 错误 " + std::to_wstring(code);
        return false;
    }
    if (!ReadTopmost(widget, current, error)) return false;
    if (current == enabled) return true;
    error = L"Windows 未确认置顶状态";
    return false;
}

inline bool SetOwner(HWND widget, HWND target, bool allowRoot, std::wstring& error) {
    HWND root = target && allowRoot ? GetAncestor(target, GA_ROOT) : nullptr;
    if (GetWindow(widget, GW_OWNER) == target) return true;

    // For an existing top-level window GWLP_HWNDPARENT changes its owner.
    SetLastError(ERROR_SUCCESS);
    LONG_PTR previous = SetWindowLongPtrW(widget, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(target));
    DWORD code = GetLastError();
    if (!previous && code != ERROR_SUCCESS) {
        error = L"无法设置窗口所有者，Windows 错误 " + std::to_wstring(code);
        return false;
    }
    HWND actual = GetWindow(widget, GW_OWNER);
    if (actual == target || (root && actual == root)) return true;
    error = L"Windows 未确认窗口所有者";
    return false;
}

inline bool Apply(HWND widget, HWND owner, bool topmost, bool allowRoot, std::wstring& error) {
    if (!topmost && !SetTopmost(widget, false, error)) return false;
    if (!SetOwner(widget, owner, allowRoot, error)) return false;
    return !topmost || SetTopmost(widget, true, error);
}

} // namespace desktop_mode

// mode: 0 = normal, 1 = desktop, 2 = topmost; originalOwner is captured before embedding.
inline bool ApplyWindowMode(HWND widget, HWND originalOwner, int mode, std::wstring& error) {
    error.clear();
    if (mode < 0 || mode > 2) {
        error = L"未知的窗口模式";
        return false;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(widget, &pid);
    if (pid != GetCurrentProcessId() || GetAncestor(widget, GA_ROOT) != widget) {
        error = L"没有取得此应用的顶层窗口";
        return false;
    }

    HWND target = IsWindow(originalOwner) ? originalOwner : nullptr;
    if (mode == 1) {
        target = desktop_mode::DesktopIcons();
        if (!target) {
            error = L"没有找到 Windows 桌面图标窗口";
            return false;
        }
    }
    HWND previousOwner = GetWindow(widget, GW_OWNER);
    bool previousTopmost;
    if (!desktop_mode::ReadTopmost(widget, previousTopmost, error)) return false;
    if (desktop_mode::Apply(widget, target, mode == 2, mode == 1, error)) return true;

    std::wstring restoreError;
    if (!IsWindow(previousOwner)) previousOwner = nullptr;
    if (!desktop_mode::Apply(widget, previousOwner, previousTopmost, false, restoreError)) {
        error += L"。恢复原状态时：" + restoreError;
    }
    return false;
}
