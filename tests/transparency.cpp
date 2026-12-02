// Pixel-level integration test. All three pictures are read from the live desktop.
// Run only on an isolated interactive desktop. Optional output saves the same raw
// captures used for measurements, including the two independent calibration areas.
#define NOMINMAX
#include "gui_test_support.h"
#include "menu_driver.h"
#include <commctrl.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <vector>

namespace {
constexpr wchar_t fixtureClass[] = L"DesktopTodoVisualTestFixture";
constexpr int fixtureWidth = 560, fixtureHeight = 592;
constexpr int widgetWidth = 448, widgetHeight = 504;
struct Rgb {
    int r, g, b;
};

LRESULT CALLBACK fixtureProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_NCCREATE) {
        const auto *info = reinterpret_cast<CREATESTRUCTW *>(l);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(info->lpCreateParams));
    }
    if (message != WM_PAINT) return DefWindowProcW(window, message, w, l);
    const auto type = GetWindowLongPtrW(window, GWLP_USERDATA);
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(window, &paint);
    RECT rect{};
    GetClientRect(window, &rect);
    const COLORREF base[] = {RGB(32, 88, 210), RGB(242, 116, 39), RGB(225, 225, 225)};
    const COLORREF mark[] = {RGB(78, 135, 234), RGB(213, 72, 24)};
    HBRUSH brush = CreateSolidBrush(base[type]);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
    if (type < 2) {
        brush = CreateSolidBrush(mark[type]);
        for (int i = 44; i < 650; i += 80) {
            RECT band = type == 0 ? RECT{i, 0, i + 22, rect.bottom} : RECT{0, i, rect.right, i + 22};
            FillRect(dc, &band, brush);
        }
        DeleteObject(brush);
    }
    EndPaint(window, &paint);
    return 0;
}

void pump(unsigned milliseconds) {
    const auto end = GetTickCount64() + milliseconds;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(10);
    } while (GetTickCount64() < end);
}

bool envIs(const wchar_t *name, const wchar_t *expected) {
    wchar_t value[64]{};
    return GetEnvironmentVariableW(name, value, 64) && std::wcscmp(value, expected) == 0;
}

struct Fixture {
    HWND window;
    Fixture(int type, int x, int y, int width, int height, bool alpha = false) {
        window =
            CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | (alpha ? WS_EX_LAYERED : 0), fixtureClass,
                            L"DesktopTodo test fixture", WS_POPUP, x, y, width, height, nullptr, nullptr,
                            GetModuleHandleW(nullptr), reinterpret_cast<void *>(INT_PTR(type)));
        require(window != nullptr, "could not create background fixture");
        if (alpha)
            require(SetLayeredWindowAttributes(window, 0, 128, LWA_ALPHA) != FALSE,
                    "could not configure calibration window");
    }
    ~Fixture() { DestroyWindow(window); }
};

struct Shot {
    std::vector<DWORD> data;
    explicit Shot(POINT origin) : data(fixtureWidth * fixtureHeight) {
        HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
        BITMAPINFO info{};
        info.bmiHeader = {sizeof(BITMAPINFOHEADER), fixtureWidth, -fixtureHeight, 1, 32, BI_RGB};
        void *pixels{};
        HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        require(bitmap && memory && screen, "could not allocate display capture");
        HGDIOBJ old = SelectObject(memory, bitmap);
        const BOOL ok =
            BitBlt(memory, 0, 0, fixtureWidth, fixtureHeight, screen, origin.x, origin.y, SRCCOPY | CAPTUREBLT);
        GdiFlush();
        if (ok) std::copy_n(static_cast<DWORD *>(pixels), data.size(), data.begin());
        SelectObject(memory, old);
        DeleteObject(bitmap);
        DeleteDC(memory);
        ReleaseDC(nullptr, screen);
        require(ok != FALSE, "could not capture real desktop");
    }
    Rgb pixel(int x, int y) const {
        DWORD p = data.at(y * fixtureWidth + x);
        return {int((p >> 16) & 255), int((p >> 8) & 255), int(p & 255)};
    }
    void save(const fs::path &file) const {
        BITMAPFILEHEADER f{};
        f.bfType = 0x4d42;
        f.bfOffBits = sizeof(f) + sizeof(BITMAPINFOHEADER);
        f.bfSize = f.bfOffBits + static_cast<DWORD>(data.size() * sizeof(DWORD));
        BITMAPINFOHEADER info{sizeof(BITMAPINFOHEADER), fixtureWidth, -fixtureHeight, 1, 32, BI_RGB};
        std::ofstream stream(file, std::ios::binary);
        stream.write(reinterpret_cast<const char *>(&f), sizeof(f));
        stream.write(reinterpret_cast<const char *>(&info), sizeof(info));
        stream.write(reinterpret_cast<const char *>(data.data()), data.size() * sizeof(DWORD));
        require(stream.good(), "could not write screenshot");
    }
};

struct Region {
    const char *name;
    RECT rect;
};
struct Measurement {
    int medianChange, medianRepeat;
    double fraction;
};
Measurement measure(const Region &region, const std::vector<Shot> &shots) {
    std::vector<int> differences, repeat;
    size_t directional = 0;
    for (int y = region.rect.top; y < region.rect.bottom; ++y) {
        for (int x = region.rect.left; x < region.rect.right; ++x) {
            auto a = shots[0].pixel(x, y), b = shots[1].pixel(x, y), a2 = shots[2].pixel(x, y);
            differences.push_back(std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)}));
            repeat.push_back(std::max({std::abs(a.r - a2.r), std::abs(a.g - a2.g), std::abs(a.b - a2.b)}));
            // Both independent backgrounds are warm red versus cool blue at every point.
            if (b.r - a.r >= 4 && a.b - b.b >= 4) ++directional;
        }
    }
    require(!differences.empty(), "empty sample region");
    std::sort(differences.begin(), differences.end());
    std::sort(repeat.begin(), repeat.end());
    Measurement m{differences[differences.size() / 2], repeat[repeat.size() / 2],
                  double(directional) / differences.size()};
    std::cout << region.name << " median_change=" << m.medianChange << " repeated_A=" << m.medianRepeat
              << " direction_fraction=" << m.fraction << std::endl;
    return m;
}

RECT relativeControl(HWND controlWindow, POINT origin) {
    RECT r{};
    GetWindowRect(controlWindow, &r);
    OffsetRect(&r, -origin.x, -origin.y);
    return r;
}
RECT fraction(RECT r, double l, double t, double right, double bottom) {
    const LONG w = r.right - r.left, h = r.bottom - r.top;
    return {r.left + LONG(w * l), r.top + LONG(h * t), r.left + LONG(w * right), r.top + LONG(h * bottom)};
}

int run(const fs::path &exe, const fs::path &output) {
    // Actual screen capture is inappropriate on a shared desktop.
    if (!envIs(L"RUNNER_ENVIRONMENT", L"github-hosted") && !envIs(L"DESKTOP_TODO_ISOLATED_VISUAL_TEST", L"1")) {
        std::cout << "Skipped: isolated interactive display required.\n";
        return 77;
    }
    HIGHCONTRASTW hc{sizeof(hc)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) && (hc.dwFlags & HCF_HIGHCONTRASTON)) {
        std::cout << "Skipped: the system high contrast theme requests an opaque surface.\n";
        return 77;
    }
    DWORD enabled = 1, bytes = sizeof(enabled);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"EnableTransparency", RRF_RT_REG_DWORD, nullptr, &enabled, &bytes) == ERROR_SUCCESS &&
        !enabled) {
        std::cout << "Skipped: Windows transparency effects are turned off.\n";
        return 77;
    }
    SetProcessDPIAware();
    RECT work{};
    require(SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0), "work area unavailable");
    if (work.right - work.left < fixtureWidth || work.bottom - work.top < fixtureHeight) {
        std::cout << "Skipped: interactive desktop too small.\n";
        return 77;
    }
    POINT origin{work.left + (work.right - work.left - fixtureWidth) / 2,
                 work.top + (work.bottom - work.top - fixtureHeight) / 2};
    constexpr int left = 64, top = 44;
    RECT wanted{origin.x + left, origin.y + top, origin.x + left + widgetWidth, origin.y + top + widgetHeight};
    WNDCLASSW wc{};
    wc.lpfnWndProc = fixtureProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = fixtureClass;
    require(RegisterClassW(&wc) != 0, "cannot register fixture");
    Fixture blue(0, origin.x, origin.y, fixtureWidth, fixtureHeight),
        orange(1, origin.x, origin.y, fixtureWidth, fixtureHeight);
    Fixture translucent(2, origin.x + 8, origin.y + 76, 30, 46, true),
        opaque(2, origin.x + 8, origin.y + 172, 30, 46);
    TestDirectory data;
    require(SetEnvironmentVariableW(L"DESKTOP_TODO_TEST_DATA_DIR", data.path.c_str()) != 0,
            "cannot isolate database");
    TestProcess app(exe);
    app.waitForWindow();
    require(fs::is_regular_file(data.path / "tasks.sqlite3"), "app did not use temporary database");
    HWND mode = control(app.window, 105);
    wchar_t label[80]{};
    send(mode, WM_GETTEXT, 80, reinterpret_cast<LPARAM>(label));
    if (!wcsstr(label, L"置顶")) selectWindowMode(mode, 2);
    require((GetWindowLongW(app.window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0,
            "widget did not enter always-on-top mode");
    HWND input = control(app.window, 101), list = control(app.window, 103);
    for (const wchar_t *title : {L"周五前完成阅读", L"整理下周的计划", L"核对工作清单"}) {
        send(input, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(title));
        send(control(app.window, 102), BM_CLICK);
    }
    require(send(list, LVM_GETITEMCOUNT) == 3, "fixture tasks not visible");
    require(SetWindowPos(app.window, HWND_TOPMOST, wanted.left, wanted.top, widgetWidth, widgetHeight,
                         SWP_SHOWWINDOW),
            "cannot place widget");
    SetForegroundWindow(app.window);
    const RECT editRect = relativeControl(input, origin), listRect = relativeControl(list, origin);
    const RECT taskRow{listRect.left, listRect.top, listRect.right, listRect.top + 26};
    const Region regions[] = {{"background", {12, 20, 32, 37}},
                              {"positive_control", {12, 84, 32, 108}},
                              {"opaque_control", {12, 180, 32, 204}},
                              {"title", {left + 24, top + 22, left + 156, top + 45}},
                              {"tasks", fraction(listRect, .2, .69, .82, .84)},
                              {"task_row", fraction(taskRow, .55, .25, .85, .85)},
                              {"input", fraction(editRect, .50, .20, .90, .80)}};
    if (!output.empty()) {
        fs::create_directories(output);
        std::ofstream geo(output / "regions.tsv");
        geo << "screen " << origin.x << ' ' << origin.y << ' ' << fixtureWidth << ' ' << fixtureHeight << '\n';
        for (const auto &r : regions)
            geo << r.name << ' ' << r.rect.left << ' ' << r.rect.top << ' ' << r.rect.right << ' '
                << r.rect.bottom << '\n';
    }
    std::cout << "Remote session=" << GetSystemMetrics(SM_REMOTESESSION)
              << ", layered style=" << ((GetWindowLongW(app.window, GWL_EXSTYLE) & WS_EX_LAYERED) != 0)
              << std::endl;
    std::vector<Shot> shots;
    for (int i = 0; i < 3; ++i) {
        HWND back = i == 1 ? orange.window : blue.window, other = i == 1 ? blue.window : orange.window;
        ShowWindow(other, SW_HIDE);
        require(
            SetWindowPos(back, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW),
            "cannot place background behind fixed widget");
        for (HWND patch : {translucent.window, opaque.window}) {
            require(SetWindowPos(patch, HWND_TOP, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW),
                    "cannot place calibration window");
        }
        require(SetWindowPos(app.window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE),
                "cannot raise widget above fixtures");
        RedrawWindow(back, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        for (HWND patch : {translucent.window, opaque.window})
            RedrawWindow(patch, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        pump(500);
        RECT actual{};
        GetWindowRect(app.window, &actual);
        require(EqualRect(&actual, &wanted), "widget moved during capture");
        // Guard the crop against an unrelated window before reading the screen.
        for (int y = 4; y < fixtureHeight; y += 14)
            for (int x = 4; x < fixtureWidth; x += 14) {
                POINT point{origin.x + x, origin.y + y};
                HWND hit = GetAncestor(WindowFromPoint(point), GA_ROOT);
                require(hit == app.window || hit == back || hit == translucent.window || hit == opaque.window,
                        "unexpected window covers the private fixture");
            }
        for (int j = 0; j < int(std::size(regions)); ++j) {
            const RECT r = regions[j].rect;
            POINT p{origin.x + (r.left + r.right) / 2, origin.y + (r.top + r.bottom) / 2};
            HWND expected = j == 0 ? back : j == 1 ? translucent.window : j == 2 ? opaque.window : app.window;
            if (GetAncestor(WindowFromPoint(p), GA_ROOT) != expected) {
                std::cerr << "Obscured region: " << regions[j].name << ", expected HWND " << expected
                          << ", observed HWND " << GetAncestor(WindowFromPoint(p), GA_ROOT) << std::endl;
                throw std::runtime_error("fixture or widget is occluded");
            }
        }
        shots.emplace_back(origin);
        if (!output.empty()) {
            const wchar_t *file = i == 0 ? L"blue" : i == 1 ? L"orange" : L"blue-repeat";
            shots.back().save(output / (std::wstring(file) + L".bmp"));
            if (envIs(L"DESKTOP_TODO_EXTERNAL_CAPTURE", L"1")) {
                // Allows an isolated X11 session to independently capture its physical framebuffer.
                std::ofstream(output / (std::wstring(file) + L".ready")).put('\n');
                const auto until = GetTickCount64() + 10000;
                while (!fs::exists(output / (std::wstring(file) + L".done"))) {
                    require(GetTickCount64() < until, "external screen capture timed out");
                    pump(25);
                }
            }
        }
    }
    send(control(app.window, 107), BM_CLICK);
    app.assertCleanExit();
    const auto background = measure(regions[0], shots), positive = measure(regions[1], shots),
               negative = measure(regions[2], shots);
    if (std::all_of(shots.begin(), shots.end(), [](const Shot &shot) {
            return std::all_of(shot.data.begin(), shot.data.end(),
                               [](DWORD pixel) { return (pixel & 0xffffff) == 0; });
        })) {
        std::cout << "Skipped: this session returned an all-black screen for all three fixture windows.\n";
        return 77;
    }
    require(background.medianChange >= 100 && background.fraction > .98 && background.medianRepeat <= 2,
            "background switch was not captured");
    require(negative.medianChange <= 2 && negative.medianRepeat <= 2, "opaque control changed");
    if (positive.medianChange < 35 || positive.fraction < .95 || positive.medianRepeat > 2) {
        std::cout << "Skipped: display capture failed the known 50%-opacity calibration.\n";
        return 77;
    }
    bool pass = true;
    for (size_t i = 3; i < std::size(regions); ++i) {
        const auto m = measure(regions[i], shots);
        pass = pass && m.medianChange >= 6 && m.fraction >= .70 && m.medianRepeat <= 2;
    }
    require(pass, "some parts of the widget did not transmit the background change");
    return 0;
}
} // namespace
int wmain(int argc, wchar_t **argv) {
    try {
        require(argc == 2 || argc == 3, "usage: transparency app.exe [screenshot-directory]");
        return run(fs::absolute(argv[1]), argc == 3 ? fs::absolute(argv[2]) : fs::path{});
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
