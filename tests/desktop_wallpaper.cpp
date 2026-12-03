#define NOMINMAX
#include "ci_wallpaper_fixture.h"
#include "desktop_mode.h"
#include "desktop_wallpaper.h"
#include <objidl.h>
#include <gdiplus.h>
#include <shobjidl.h>
#include <commctrl.h>
#include <oleacc.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

namespace {
using Microsoft::WRL::ComPtr;
using ShellString = std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)>;
constexpr int size = 160;

bool envIs(const wchar_t* name, const wchar_t* wanted) {
    wchar_t value[48]{};
    return GetEnvironmentVariableW(name, value, 48) && !wcscmp(value, wanted);
}

int skip(const char* why) {
    std::printf("SKIP: %s\n", why);
    return 77;
}

struct Window {
    HWND handle{};
    ~Window() {
        if (handle) DestroyWindow(handle);
    }
};

void reportDesktopChildren(IAccessible* list, long count) {
    if (!list || count <= 0 || count > 32) return;
    std::vector<VARIANT> entries(count);
    long found{};
    if (SUCCEEDED(AccessibleChildren(list, 0, count, entries.data(), &found))) {
        for (long i = 0; i < found; ++i) {
            auto& entry = entries[i];
            IAccessible* object = list;
            ComPtr<IAccessible> child;
            VARIANT id{};
            id.vt = VT_I4;
            if (entry.vt == VT_DISPATCH && entry.pdispVal &&
                SUCCEEDED(entry.pdispVal->QueryInterface(IID_PPV_ARGS(&child))))
                object = child.Get();
            else if (entry.vt == VT_I4)
                id.lVal = entry.lVal;
            else
                continue;
            VARIANT role{}, state{};
            long x{}, y{}, w{}, h{};
            HWND handle{};
            wchar_t windowClass[48]{};
            if (WindowFromAccessibleObject(object, &handle) == S_OK && handle)
                GetClassNameW(handle, windowClass, 48);
            object->get_accRole(id, &role);
            object->get_accState(id, &state);
            const HRESULT location = object->accLocation(&x, &y, &w, &h, id);
            std::fprintf(stderr,
                         "Desktop item %ld role=%ld state=%lx class=%ls rect=(%ld,%ld %ldx%ld) hr=%lx\n", i,
                         role.vt == VT_I4 ? role.lVal : -1L, state.vt == VT_I4 ? state.lVal : 0L, windowClass,
                         x, y, w, h, location);
            VariantClear(&role);
            VariantClear(&state);
        }
    }
    for (auto& entry : entries) VariantClear(&entry);
}

// Render the actual file using GDI+ directly into the widget-sized reference
// patch. The production sampler separately decodes and resizes it with WIC.
bool renderReference(Gdiplus::Bitmap& patch, Gdiplus::Bitmap& file, DESKTOP_WALLPAPER_POSITION mode,
                     COLORREF fill, const RECT& monitor, POINT origin) {
    double w = file.GetWidth(), h = file.GetHeight();
    if (!w || !h) return false;
    const double mw = monitor.right - monitor.left, mh = monitor.bottom - monitor.top;
    if (mode == DWPOS_STRETCH) {
        w = mw;
        h = mh;
    } else if (mode == DWPOS_FIT || mode == DWPOS_FILL) {
        const double factor = mode == DWPOS_FIT ? std::min(mw / w, mh / h) : std::max(mw / w, mh / h);
        w = std::max(1., std::round(w * factor));
        h = std::max(1., std::round(h * factor));
    }
    Gdiplus::Graphics g(&patch);
    g.Clear(Gdiplus::Color(255, GetRValue(fill), GetGValue(fill), GetBValue(fill)));
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBilinear);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    return g.DrawImage(&file, Gdiplus::Rect(monitor.left + static_cast<int>((mw - w) / 2) - origin.x,
                                            monitor.top + static_cast<int>((mh - h) / 2) - origin.y,
                                            static_cast<int>(w), static_cast<int>(h))) == Gdiplus::Ok;
}

int verify() {
    if (GetSystemMetrics(SM_REMOTESESSION) || !GetShellWindow() || !desktop_mode::DesktopIcons())
        return skip("interactive local Explorer desktop is unavailable");
    CiWallpaperFixture fixture;
    const bool installed = fixture.prepare();
    DWORD type{}, bytes = sizeof(type);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Wallpapers",
                     L"BackgroundType", RRF_RT_REG_DWORD, nullptr, &type, &bytes) != ERROR_SUCCESS ||
        type != 0)
        return skip("Explorer has no explicitly selected static Picture; desktop settings are left intact");

    ComPtr<IDesktopWallpaper> system;
    if (FAILED(CoCreateInstance(__uuidof(DesktopWallpaper), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&system))))
        return skip("the IDesktopWallpaper server is unavailable");
    DESKTOP_SLIDESHOW_STATE slideshow{};
    DESKTOP_WALLPAPER_POSITION mode{};
    COLORREF fill{};
    if (FAILED(system->GetStatus(&slideshow)) ||
        (slideshow & (DSS_SLIDESHOW | DSS_DISABLED_BY_REMOTE_SESSION)) || FAILED(system->GetPosition(&mode)) ||
        mode == DWPOS_SPAN || mode == DWPOS_TILE || FAILED(system->GetBackgroundColor(&fill)))
        return skip("unsupported slideshow, remote session, or wallpaper layout");

    wchar_t* raw{};
    if (FAILED(system->GetMonitorDevicePathAt(0, &raw))) return skip("no configured monitor");
    ShellString monitorID(raw, CoTaskMemFree);
    RECT monitor{};
    raw = nullptr;
    if (system->GetMonitorRECT(monitorID.get(), &monitor) != S_OK ||
        FAILED(system->GetWallpaper(monitorID.get(), &raw)))
        return skip("monitor is disconnected");
    ShellString path(raw, CoTaskMemFree);
    if (!path || !*path) return skip("monitor has no wallpaper file");

    const POINT origin{monitor.left + (monitor.right - monitor.left - size) / 2,
                       monitor.top + (monitor.bottom - monitor.top - size) / 2};
    const RECT area{origin.x, origin.y, origin.x + size, origin.y + size};
    Window probe{CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED, L"STATIC", L"", WS_POPUP,
                                 origin.x, origin.y, size, size, nullptr, nullptr, GetModuleHandleW(nullptr),
                                 nullptr)};
    if (!probe.handle || !SetLayeredWindowAttributes(probe.handle, 0, 1, LWA_ALPHA)) return 1;
    std::wstring error;
    if (!ApplyWindowMode(probe.handle, GetWindow(probe.handle, GW_OWNER), 1, error))
        return skip("Explorer did not accept the test window as a desktop-owned window");
    ShowWindow(probe.handle, SW_SHOWNOACTIVATE);
    HWND host = GetAncestor(desktop_mode::DesktopIcons(), GA_ROOT);
    HWND above = GetWindow(host, GW_HWNDPREV);
    if (above != probe.handle && !SetWindowPos(probe.handle, above, 0, 0, 0, 0,
                                               SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_NOACTIVATE))
        return 1;

    glass::DesktopWallpaper source;
    source.update(probe.handle, true, area);
    const auto sampler = source.sampler();
    if (!sampler.sample) {
        if (!installed)
            return skip("the production source rejected the file, desktop geometry or icon coverage");
        HWND icons = desktop_mode::DesktopIcons();
        ComPtr<IAccessible> accessible;
        long children = -1;
        if (SUCCEEDED(AccessibleObjectFromWindow(icons, OBJID_CLIENT, IID_PPV_ARGS(&accessible))))
            accessible->get_accChildCount(&children);
        std::fprintf(stderr,
                     "Hosted picture rejected: native icons=%lld accessible=%ld host=%p owner=%p next=%p\n",
                     static_cast<long long>(SendMessageW(icons, LVM_GETITEMCOUNT, 0, 0)), children, host,
                     GetWindow(probe.handle, GW_OWNER), GetWindow(probe.handle, GW_HWNDNEXT));
        reportDesktopChildren(accessible.Get(), children);
        return 1;
    }
    Gdiplus::Bitmap file(path.get()), reference(size, size, PixelFormat32bppARGB);
    if (!renderReference(reference, file, mode, fill, monitor, origin)) return 1;
    int checked = 0, matched = 0;
    for (int y = 8; y < size; y += 16)
        for (int x = 8; x < size; x += 16) {
            COLORREF actual{};
            if (!sampler.sample(sampler.context, origin.x + x + .5f, origin.y + y + .5f, actual)) continue;
            Gdiplus::Color expected;
            if (reference.GetPixel(x, y, &expected) != Gdiplus::Ok) return 1;
            ++checked;
            if (std::abs(int(expected.GetR()) - GetRValue(actual)) <= 18 &&
                std::abs(int(expected.GetG()) - GetGValue(actual)) <= 18 &&
                std::abs(int(expected.GetB()) - GetBValue(actual)) <= 18)
                ++matched;
        }
    if (checked < 8 && !installed) return skip("too little verified wallpaper is visible at the sample points");
    std::printf("Real wallpaper: %d/%d desktop samples agree with the independent GDI+ reference\n", matched,
                checked);
    if (checked < 8 || matched < checked * .9) return 1;

    std::vector<DWORD> baseline(size * size), lens(size * size);
    const auto theme = glass::theme(false, false, true);
    glass::paint(reinterpret_cast<BYTE*>(baseline.data()), size, size, 96, theme, {}, false, nullptr, nullptr);
    glass::paint(reinterpret_cast<BYTE*>(lens.data()), size, size, 96, theme, {}, false, nullptr, nullptr, {},
                 sampler, origin);
    unsigned changed = 0, clearRim = 0;
    for (int y = 30; y < size - 30; ++y) {
        COLORREF c{};
        if (sampler.sample(sampler.context, origin.x + 2.5f, origin.y + y + .5f, c) &&
            sampler.sample(sampler.context, origin.x + 6.5f, origin.y + y + .5f, c))
            ++clearRim;
        for (int x = 1; x < 8; ++x)
            if (baseline[y * size + x] != lens[y * size + x]) ++changed;
    }
    if (!clearRim && !installed) return skip("the outer edge is covered by desktop icons");
    std::printf("Real wallpaper: %u outer-edge pixels changed; center equal=%d\n", changed,
                int(baseline[size * (size / 2) + size / 2] == lens[size * (size / 2) + size / 2]));
    return changed && baseline[size * (size / 2) + size / 2] == lens[size * (size / 2) + size / 2] ? 0 : 1;
}
} // namespace

int main() {
    if (!(envIs(L"GITHUB_ACTIONS", L"true") && envIs(L"RUNNER_ENVIRONMENT", L"github-hosted")) &&
        !envIs(L"DESKTOP_TODO_ISOLATED_VISUAL_TEST", L"1"))
        return skip("requires an isolated visual-test desktop");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    Gdiplus::GdiplusStartupInput config;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &config, nullptr) != Gdiplus::Ok) {
        CoUninitialize();
        return 1;
    }
    const int result = verify();
    Gdiplus::GdiplusShutdown(token);
    CoUninitialize();
    return result;
}
