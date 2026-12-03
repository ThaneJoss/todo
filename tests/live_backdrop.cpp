#define NOMINMAX
#include "live_backdrop.h"
#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cwchar>
#include <vector>

namespace {
constexpr int side = 144;
constexpr int border = 64;
constexpr COLORREF ink = RGB(245, 5, 170);
int phase = 0;

bool envIs(const wchar_t* key, const wchar_t* wanted) {
    wchar_t text[48]{};
    return GetEnvironmentVariableW(key, text, 48) && !wcscmp(text, wanted);
}

COLORREF stripe(int x) {
    return ((x / 4 + phase) & 1) ? RGB(29, 184, 215) : RGB(204, 63, 34);
}

LRESULT CALLBACK fixtureProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCALCSIZE) return 0;
    if (msg == WM_PAINT) {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(window, &paint);
        RECT client{};
        GetClientRect(window, &client);
        auto brush = reinterpret_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        if (GetWindowLongPtrW(window, GWLP_USERDATA) == 1) {
            SetDCBrushColor(dc, ink);
            FillRect(dc, &client, brush);
        } else {
            for (int x = 0; x < client.right; x += 4) {
                RECT band{x, 0, x + 4, client.bottom};
                SetDCBrushColor(dc, stripe(x));
                FillRect(dc, &band, brush);
            }
        }
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, msg, wp, lp);
}

struct Window {
    HWND hwnd{};
    ~Window() { if (hwnd) DestroyWindow(hwnd); }
};

bool show(Window& window, const RECT& r, bool solid, bool layered, DWORD frameStyle = 0) {
    const DWORD ex = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | (layered ? WS_EX_LAYERED : 0);
    window.hwnd = CreateWindowExW(ex, L"DesktopTodoLiveFixture", L"", WS_POPUP | frameStyle, r.left, r.top,
                                   r.right - r.left, r.bottom - r.top, nullptr, nullptr,
                                   GetModuleHandleW(nullptr), nullptr);
    if (!window.hwnd) return false;
    SetWindowLongPtrW(window.hwnd, GWLP_USERDATA, solid);
    if (layered && !SetLayeredWindowAttributes(window.hwnd, 0, 255, LWA_ALPHA)) return false;
    if (!SetWindowPos(window.hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                      SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOMOVE)) return false;
    return RedrawWindow(window.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW) != FALSE;
}

int run() {
    RECT work{};
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0) ||
        work.right - work.left < side + 2 * border || work.bottom - work.top < side + 2 * border)
        return 77;
    const LONG x = (work.left + work.right - side) / 2, y = (work.top + work.bottom - side) / 2;
    const RECT box{x, y, x + side, y + side};
    RECT wide = box;
    InflateRect(&wide, border, border);
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = fixtureProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"DesktopTodoLiveFixture";
    if (!RegisterClassExW(&cls)) return 1;
    Window back, top;
    if (!show(back, wide, false, false)) return 1;
    BOOL nc{};
    const bool nativeFrame = SUCCEEDED(DwmGetWindowAttribute(back.hwnd, DWMWA_NCRENDERING_ENABLED, &nc, sizeof(nc)));
    if (!show(top, box, true, true, nativeFrame ? WS_THICKFRAME : 0)) {
        std::printf("Could not show both isolated windows: %lu\n", GetLastError());
        return 1;
    }
    glass::LiveBackdrop live;
    const auto theme = glass::theme(false, false, true);
    std::array<std::vector<DWORD>, 2> painted;
    for (int frame = 0; frame < 2; ++frame) {
        phase = frame;
        RedrawWindow(back.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        GdiFlush();
        DwmFlush();
        const COLORREF expected = stripe(border - 2);
        bool matched = false;
        COLORREF actual{};
        for (int attempt = 0; attempt < 40 && !matched; ++attempt) {
            live.update(top.hwnd, box, 96);
            auto source = live.sampler();
            matched = source.outside &&
                      source.outside(source.context, x + 2.5f, y + side / 2.f, -1, 0, 0, actual) &&
                      actual == expected;
            if (!matched) Sleep(25);
        }
        if (!matched) {
            const auto source = live.sampler();
            BOOL composition{}, nonClient{};
            HRESULT dwm = DwmIsCompositionEnabled(&composition);
            HRESULT nc = DwmGetWindowAttribute(top.hwnd, DWMWA_NCRENDERING_ENABLED, &nonClient, sizeof(nonClient));
            HDC screen = GetDC(nullptr);
            COLORREF visible = GetPixel(screen, x - 2, y + side / 2);
            ReleaseDC(nullptr, screen);
            std::printf("Live exterior failed at phase %d, got %06lx expected %06lx visible %06lx; "
                        "sampler=%d DWM=%lx/%d NC=%lx/%d lower=%p backdrop=%p\n", phase, actual, expected,
                        visible, int(source.outside != nullptr), static_cast<unsigned long>(dwm), composition,
                        static_cast<unsigned long>(nc), nonClient, static_cast<void*>(GetWindow(top.hwnd, GW_HWNDNEXT)),
                        static_cast<void*>(back.hwnd));
            return 1;
        }
        painted[phase].resize(side * side);
        glass::paint(reinterpret_cast<BYTE*>(painted[phase].data()), side, side, 96, theme, {}, false,
                     nullptr, nullptr, {}, live.sampler(), {x, y});
    }
    int changed = 0, interior = 0;
    for (int row = 0; row < side; ++row)
        for (int col = 0; col < side; ++col) {
            if (painted[0][row * side + col] == painted[1][row * side + col]) continue;
            if (col < 9 && row > 25 && row < side - 25) ++changed;
            if (col >= 24 && col < side - 24 && row >= 24 && row < side - 24) ++interior;
        }
    int steady = 0;
    for (int attempt = 0; attempt < 30 && steady < 2; ++attempt) {
        Sleep(20);
        const bool changed = live.update(top.hwnd, box, 96);
        steady = !changed && live.sampler().outside ? steady + 1 : 0;
    }
    if (steady < 2) {
        std::puts("Stationary fixture did not settle");
        return 1;
    }
    if (nativeFrame && (FAILED(DwmGetWindowAttribute(top.hwnd, DWMWA_NCRENDERING_ENABLED, &nc, sizeof(nc))) || nc)) {
        std::puts("The widget's native nonclient frame is still drawing outside its client area");
        return 1;
    }
    // A higher popup crosses the left side only. Its pixels cannot supply the
    // glass underneath it; the other side still sees the striped fixture.
    Window popup;
    const RECT cover{x - 21, y + 22, x + 12, y + side - 22};
    if (!show(popup, cover, true, false)) {
        std::puts("Could not show isolated popup");
        return 1;
    }
    DwmFlush();
    live.update(top.hwnd, box, 96);
    const auto masked = live.sampler();
    COLORREF color{};
    const bool left = masked.outside && masked.outside(masked.context, x + 2.5f, y + side / 2.f, -1, 0, 0, color);
    const bool right = masked.outside && masked.outside(masked.context, box.right - 2.5f, y + side / 2.f,
                                                         1, 0, 0, color);
    if (left || !right) {
        std::printf("Popup mask failed: available=%d left=%d right=%d\n", int(masked.outside != nullptr),
                    int(left), int(right));
        return 1;
    }
    std::printf("Stationary live glass: %d left-rim pixels changed, %d interior pixels changed, "
                "popup masked, native resize frame=%d\n", changed, interior, int(nativeFrame));
    return changed > 40 && interior == 0 ? 0 : 1;
}
} // namespace

int main() {
    if (!(envIs(L"GITHUB_ACTIONS", L"true") && envIs(L"RUNNER_ENVIRONMENT", L"github-hosted")) &&
        !envIs(L"DESKTOP_TODO_ISOLATED_VISUAL_TEST", L"1")) {
        std::puts("SKIP: isolated visual-test desktop required");
        return 77;
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Gdiplus::GdiplusStartupInput init;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &init, nullptr) != Gdiplus::Ok) return 1;
    const int result = run();
    Gdiplus::GdiplusShutdown(token);
    return result;
}
