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
    Fixture(int type, int x, int y, int width, int height, bool alpha = false, bool canActivate = false) {
        window = CreateWindowExW(
            WS_EX_TOOLWINDOW | (canActivate ? 0 : WS_EX_NOACTIVATE) | (alpha ? WS_EX_LAYERED : 0), fixtureClass,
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

DWORD primaryButton(bool down) {
    if (GetSystemMetrics(SM_SWAPBUTTON)) return down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
    return down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
}

void clickOwnedWindow(HWND root, POINT point) {
    require(GetAncestor(WindowFromPoint(point), GA_ROOT) == root, "focus click would miss its target");
    require(SetCursorPos(point.x, point.y) != 0, "could not place pointer for focus click");
    INPUT events[2]{};
    for (auto &event : events)
        event.type = INPUT_MOUSE;
    events[0].mi.dwFlags = primaryButton(true);
    events[1].mi.dwFlags = primaryButton(false);
    require(SendInput(2, events, sizeof(INPUT)) == 2, "could not click the test window");
}

void checkActivation(HWND widget, HWND other, HWND list, POINT origin, RECT edit, RECT rows, RECT dragBand,
                     const fs::path &output) {
    RECT peer{};
    GetWindowRect(other, &peer);
    const POINT peerClick{(peer.left + peer.right) / 2, (peer.top + peer.bottom) / 2};
    const POINT listClick{origin.x + (rows.left + rows.right) / 2, origin.y + rows.bottom - 12};
    const POINT parked{origin.x + 40, origin.y + 20};
    const Region regions[] = {{"empty drag band", dragBand},
                              {"empty list", fraction(rows, .22, .71, .77, .83)},
                              {"entry material", fraction(edit, .55, .24, .86, .75)}};
    // Keep the EDIT unfocused, with no selected row, across both foreground states.
    clickOwnedWindow(widget, listClick);
    pump(100);
    const auto selection = send(list, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED);
    std::vector<Shot> history;
    for (int i = 0; i < 4; ++i) {
        const bool active = i % 2 == 0;
        const HWND target = active ? widget : other;
        const POINT point = active ? listClick : peerClick;
        if (GetForegroundWindow() != target) {
            clickOwnedWindow(target, point);
            const auto deadline = GetTickCount64() + 2500;
            while (GetForegroundWindow() != target && GetTickCount64() < deadline)
                pump(20);
        }
        require(GetForegroundWindow() == target, "foreground did not reach the intended test window");
        require(SetCursorPos(parked.x, parked.y) != 0, "cannot park pointer outside widget");
        pump(350);
        GUITHREADINFO inputState{sizeof(inputState)};
        require(GetGUIThreadInfo(GetWindowThreadProcessId(widget, nullptr), &inputState) &&
                    inputState.hwndFocus != control(widget, 101),
                "text entry unexpectedly acquired focus");
        require(send(list, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED) == selection,
                "the selected task changed during activation");
        for (const auto &r : regions) {
            const POINT p{origin.x + (r.rect.left + r.rect.right) / 2,
                          origin.y + (r.rect.top + r.rect.bottom) / 2};
            require(GetAncestor(WindowFromPoint(p), GA_ROOT) == widget,
                    "another window covered the sampled material");
        }
        history.emplace_back(origin);
        if (!output.empty()) history.back().save(output / (L"focus-" + std::to_wstring(i) + L".bmp"));
    }
    for (const auto &region : regions) {
        size_t changed = 0;
        for (int y = region.rect.top; y < region.rect.bottom; ++y)
            for (int x = region.rect.left; x < region.rect.right; ++x) {
                const size_t offset = y * fixtureWidth + x;
                const DWORD first = history.front().data[offset];
                for (size_t i = 1; i < history.size(); ++i) {
                    if ((first ^ history[i].data[offset]) & 0x00ffffffu) {
                        ++changed;
                        break;
                    }
                }
            }
        std::cout << "Activation " << region.name << ": " << changed << " changed RGB pixels" << std::endl;
        require(changed == 0, "widget material changed when the foreground window changed");
    }
}

void mouseEvent(DWORD flags, DWORD amount = 0) {
    INPUT event{};
    event.type = INPUT_MOUSE;
    event.mi.dwFlags = flags;
    event.mi.mouseData = amount;
    require(SendInput(1, &event, sizeof(event)) == 1, "could not send a physical mouse event");
}

void checkPointerActions(HWND widget, HWND list, HWND edit) {
    const UINT dpi = GetDpiForWindow(widget);
    POINT strip{MulDiv(20, dpi, 96), MulDiv(12, dpi, 96)};
    ClientToScreen(widget, &strip);
    require(GetAncestor(WindowFromPoint(strip), GA_ROOT) == widget &&
                send(widget, WM_NCHITTEST, 0, MAKELPARAM(strip.x, strip.y)) == HTCAPTION,
            "empty strip is not a draggable nonclient area");
    const auto rightClick = [&](POINT screen, HWND target) {
        require(WindowFromPoint(screen) == target, "right-click would miss its intended control");
        require(SetCursorPos(screen.x, screen.y), "could not position the test mouse");
        mouseEvent(primaryButton(true) == MOUSEEVENTF_LEFTDOWN ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN);
        mouseEvent(primaryButton(false) == MOUSEEVENTF_LEFTUP ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP);
    };
    // Only an actual click exercises WM_NCRBUTTONDOWN/UP on HTCAPTION. A posted
    // client-area right-click would miss regressions in default caption tracking.
    rightClick(strip, widget);
    HWND popup = menu_test::waitPopup(widget);
    menu_test::chooseMode(popup, 0);
    waitFor([&] { return !(GetWindowLongPtrW(widget, GWL_EXSTYLE) & WS_EX_TOPMOST); },
            "a physical right-click on the drag strip did not select ordinary mode");
    RECT viewport{};
    GetClientRect(list, &viewport);
    POINT blank{viewport.right / 2, viewport.bottom - 8};
    ClientToScreen(list, &blank);
    rightClick(blank, list);
    popup = menu_test::waitPopup(list);
    menu_test::chooseMode(popup, 2);
    waitFor([&] { return (GetWindowLongPtrW(widget, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; },
            "a physical right-click on blank list space did not select topmost mode");
    POINT row{MulDiv(75, dpi, 96), MulDiv(18, dpi, 96)};
    ClientToScreen(list, &row);
    rightClick(row, list);
    popup = menu_test::waitPopup(list, 350);
    if (popup) {
        int mode = menu_test::checkedMode(popup);
        menu_test::dismiss(popup);
        require(mode == -1, "a physical right-click on a task opened the window mode menu");
    }
    send(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"编辑菜单"));
    send(edit, EM_SETSEL, 0, 0);
    POINT entry{6, 6};
    ClientToScreen(edit, &entry);
    rightClick(entry, edit);
    popup = menu_test::waitPopup(edit);
    require(popup, "a physical right-click did not open the edit menu");
    if (menu_test::isEditMenu(popup))
        menu_test::dismiss(popup);
    else {
        require(menu_test::checkedMode(popup) == menu_test::unknownMode, "edit menu was replaced");
        menu_test::pressMenuKey(popup, VK_END);
        menu_test::pressMenuKey(popup, VK_RETURN);
        waitFor(
            [&] {
                const auto selected = send(edit, EM_GETSEL);
                return LOWORD(selected) == 0 && HIWORD(selected) == 4;
            },
            "Select All from the real edit menu failed");
    }
    send(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L""));
    // Move the same top-level widget using a real nonclient drag, then restore it
    // to the original fixture position for the independent scrollbar measurement.
    RECT original{};
    GetWindowRect(widget, &original);
    require(SetCursorPos(strip.x, strip.y), "could not position the drag");
    mouseEvent(primaryButton(true));
    for (int i = 1; i <= 6; ++i) {
        SetCursorPos(strip.x + 5 * i, strip.y + 3 * i);
        pump(35);
    }
    mouseEvent(primaryButton(false));
    waitFor(
        [&] {
            RECT r{};
            GetWindowRect(widget, &r);
            return std::abs(r.left - original.left - 30) <= 2 && std::abs(r.top - original.top - 18) <= 2;
        },
        "the blank strip did not move the window under a real drag");
    SetWindowPos(widget, nullptr, original.left, original.top, 0, 0,
                 SWP_NOZORDER | SWP_NOSIZE | SWP_NOACTIVATE);
    std::cout << "Physical empty-strip/list menus, edit menu, task hit test and drag passed." << std::endl;
}

SCROLLBARINFO verticalBar(HWND list) {
    SCROLLBARINFO bar{sizeof(bar)};
    if (GetScrollBarInfo(list, OBJID_VSCROLL, &bar) &&
        !(bar.rgstate[0] & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN)) &&
        bar.xyThumbBottom > bar.xyThumbTop)
        return bar;
    // Some window systems expose nonclient scrollbar information only to the
    // owning process. The list client edge and its documented item/page counts
    // still locate the native track and the center of the grip.
    require((GetWindowLongW(list, GWL_STYLE) & WS_VSCROLL) != 0, "overflowing list has no vertical scrollbar");
    RECT client{}, window{};
    GetClientRect(list, &client);
    GetWindowRect(list, &window);
    MapWindowPoints(list, HWND_DESKTOP, reinterpret_cast<POINT *>(&client), 2);
    bar.rcScrollBar = {client.right, client.top, window.right, client.bottom};
    require(bar.rcScrollBar.right > bar.rcScrollBar.left, "list client has no vertical scrollbar gutter");
    bar.dxyLineButton = GetSystemMetrics(SM_CYVSCROLL);
    const int length = client.bottom - client.top - 2 * bar.dxyLineButton;
    const int count = static_cast<int>(send(list, LVM_GETITEMCOUNT));
    const int page = static_cast<int>(send(list, LVM_GETCOUNTPERPAGE));
    const int first = static_cast<int>(send(list, LVM_GETTOPINDEX));
    const int grip = std::max(GetSystemMetrics(SM_CYVTHUMB), MulDiv(length, page, count));
    bar.xyThumbTop = bar.dxyLineButton + MulDiv(length - grip, first, std::max(1, count - page));
    bar.xyThumbBottom = bar.xyThumbTop + grip;
    return bar;
}

void checkScrolling(HWND widget, HWND list, POINT origin, const fs::path &output) {
    constexpr int itemCount = 35;
    HWND edit = control(widget, 101);
    for (int n = static_cast<int>(send(list, LVM_GETITEMCOUNT)); n < itemCount; ++n) {
        const auto label = L"滚动 " + std::to_wstring(n + 1);
        send(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(label.c_str()));
        send(control(widget, 102), BM_CLICK);
    }
    require(send(list, LVM_GETITEMCOUNT) == itemCount, "scroll fixture has the wrong task count");
    const RECT listRect = relativeControl(list, origin);
    const POINT viewport{origin.x + (listRect.left + listRect.right) / 2,
                         origin.y + (listRect.top + listRect.bottom) / 2};
    const POINT parked{origin.x + 40, origin.y + 20};
    POINT dragPoint{MulDiv(20, GetDpiForWindow(widget), 96), MulDiv(12, GetDpiForWindow(widget), 96)};
    ClientToScreen(widget, &dragPoint);
    clickOwnedWindow(widget, dragPoint);
    pump(150);
    send(list, LVM_ENSUREVISIBLE, 0, FALSE);
    waitFor([&] { return send(list, LVM_GETTOPINDEX) == 0; }, "could not reach the first task");
    require(GetAncestor(WindowFromPoint(viewport), GA_ROOT) == widget, "list under pointer is obscured");
    require(SetCursorPos(viewport.x, viewport.y) != 0, "cannot move mouse over task list");
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    if (lines) {
        mouseEvent(MOUSEEVENTF_WHEEL, static_cast<DWORD>(-WHEEL_DELTA));
        waitFor([&] { return send(list, LVM_GETTOPINDEX) > 0; }, "real mouse wheel did not move the list");
        std::cout << "Wheel moved first visible task to " << send(list, LVM_GETTOPINDEX) << std::endl;
        // Return by the same user interaction that moved the viewport. A direct
        // LVM_ENSUREVISIBLE updates the logical position before native painting.
        mouseEvent(MOUSEEVENTF_WHEEL, WHEEL_DELTA);
    }
    waitFor([&] { return send(list, LVM_GETTOPINDEX) == 0; }, "could not reset list to its top");
    SCROLLBARINFO start = verticalBar(list);
    SCROLLBARINFO horizontal{sizeof(horizontal)};
    const bool horizontalVisible =
        GetScrollBarInfo(list, OBJID_HSCROLL, &horizontal)
            ? !(horizontal.rgstate[0] & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN))
            : (GetWindowLongW(list, GWL_STYLE) & WS_HSCROLL) != 0;
    require(!horizontalVisible, "short task titles produced a second horizontal scrollbar");
    require(SetCursorPos(parked.x, parked.y), "could not park pointer");
    pump(350);
    Shot before(origin);
    const auto &b = start.rcScrollBar;
    const POINT thumb{(b.left + b.right) / 2, b.top + (start.xyThumbTop + start.xyThumbBottom) / 2};
    const int endY =
        b.bottom - std::max<LONG>(1, start.dxyLineButton) - (start.xyThumbBottom - start.xyThumbTop) / 2 - 1;
    require(GetAncestor(WindowFromPoint(thumb), GA_ROOT) == widget, "native scrollbar thumb is obscured");
    require(SetCursorPos(thumb.x, thumb.y) != 0, "cannot position pointer on scrollbar");
    mouseEvent(primaryButton(true));
    pump(90);
    for (int n = 1; n <= 10; ++n) {
        SetCursorPos(thumb.x, thumb.y + (endY - thumb.y) * n / 10);
        pump(30);
    }
    mouseEvent(primaryButton(false));
    SetCursorPos(parked.x, parked.y);
    pump(350);
    int at = static_cast<int>(send(list, LVM_GETTOPINDEX)),
        perPage = static_cast<int>(send(list, LVM_GETCOUNTPERPAGE));
    SCROLLBARINFO finish = verticalBar(list);
    std::cout << "Scrollbar drag: first=" << at << " visible=" << perPage << " total=" << itemCount << " thumb "
              << start.xyThumbTop << " -> " << finish.xyThumbTop << std::endl;
    require(at >= itemCount - perPage - 2 && at < itemCount,
            "dragging the native thumb failed to reach the final page");
    require(finish.xyThumbTop > start.xyThumbBottom && EqualRect(&start.rcScrollBar, &finish.rcScrollBar),
            "scrollbar geometry did not track the native drag");
    Shot after(origin);
    if (!output.empty()) {
        before.save(output / "scroll-top.bmp");
        after.save(output / "scroll-bottom.bmp");
    }
    const int left = b.left - origin.x, top = b.top - origin.y, right = b.right - origin.x;
    const int height = b.bottom - b.top, width = right - left, center = (left + right) / 2;
    const int scanLeft = std::max(0, left - 18);
    auto delta = [&](int x, int y) {
        const auto a = before.pixel(x, y), z = after.pixel(x, y);
        return std::max({std::abs(a.r - z.r), std::abs(a.g - z.g), std::abs(a.b - z.b)});
    };
    std::cout << "Scrollbar capture: rect " << left << ',' << top << " .. " << right << ',' << top + height
              << ", local native grip " << start.xyThumbTop << ".." << start.xyThumbBottom << " -> "
              << finish.xyThumbTop << ".." << finish.xyThumbBottom << std::endl;
    std::ofstream profile;
    if (!output.empty()) {
        profile.open(output / "scroll-profile.tsv");
        profile << "x=" << scanLeft << ".." << right << " native x=" << left << ".." << right
                << " center=" << center << " native y=" << top << ".." << top + height << "\n"
                << "y\tbeforeCenterRGB\tafterCenterRGB\tmaxDelta\tchangedColumns\n";
        for (int y = top; y < top + height; ++y) {
            int peak = 0;
            std::string changes;
            for (int x = scanLeft; x < right; ++x) {
                const int value = delta(x, y);
                peak = std::max(peak, value);
                changes += value >= 8 ? '#' : '.';
            }
            profile << y << '\t' << std::hex << (before.data[y * fixtureWidth + center] & 0xffffff) << '\t'
                    << (after.data[y * fixtureWidth + center] & 0xffffff) << std::dec << '\t' << peak << '\t'
                    << changes << '\n';
        }
    }
    // Require one narrow, continuous band over most of each native grip. A
    // horizontal task separator affects only a few rows. A second scrollbar
    // contributes a separate band; an absent or shifted grip fails the test.
    bool unique = true;
    for (const auto &position : {start, finish}) {
        const int first = top + position.xyThumbTop, last = top + position.xyThumbBottom;
        const int minCoverage = std::max(2, (last - first) * 2 / 3);
        int runs = 0, begin = right, end = scanLeft - 1, peakCoverage = 0;
        bool changing = false;
        for (int x = scanLeft; x < right; ++x) {
            int count = 0;
            for (int y = first; y < last; ++y)
                if (delta(x, y) >= 8) ++count;
            const bool moved = count >= minCoverage;
            if (moved) {
                begin = std::min(begin, x);
                end = std::max(end, x);
            }
            if (moved && !changing) ++runs;
            changing = moved;
            peakCoverage = std::max(peakCoverage, count);
        }
        std::cout << "Moving thumb y=" << first << ".." << last << " bands=" << runs << " x=" << begin << ".."
                  << end << " peak coverage=" << peakCoverage << '/' << last - first << std::endl;
        unique = unique && runs == 1 && begin >= left && end < right &&
                 std::abs((begin + end) / 2 - center) <= std::max(2, width / 5) &&
                 end - begin + 1 <= std::max(6, width / 2);
    }
    require(unique, "captured frames must show one slim moving thumb centered on each native grip");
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
        opaque(2, origin.x + 8, origin.y + 172, 30, 46, false, true);
    TestDirectory data;
    require(SetEnvironmentVariableW(L"DESKTOP_TODO_TEST_DATA_DIR", data.path.c_str()) != 0,
            "cannot isolate database");
    TestProcess app(exe);
    app.waitForWindow();
    require(fs::is_regular_file(data.path / "tasks.sqlite3"), "app did not use temporary database");
    selectWindowMode(app.window, 2);
    waitFor([&] { return (GetWindowLongW(app.window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; },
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
    // The blank draggable strip ends where the real list starts. Use its center,
    // away from the resize edge and from action buttons at the right.
    POINT clientOrigin{};
    ClientToScreen(app.window, &clientOrigin);
    const RECT strip{clientOrigin.x - origin.x, clientOrigin.y - origin.y,
                     clientOrigin.x - origin.x + widgetWidth, listRect.top};
    const RECT dragBand = fraction(strip, .18, .35, .43, .65);
    const RECT taskRow{listRect.left, listRect.top, listRect.right, listRect.top + 26};
    const Region regions[] = {{"background", {12, 20, 32, 37}},
                              {"positive_control", {12, 84, 32, 108}},
                              {"opaque_control", {12, 180, 32, 204}},
                              {"empty drag band", dragBand},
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
    checkActivation(app.window, opaque.window, list, origin, editRect, listRect, dragBand, output);
    checkPointerActions(app.window, list, input);
    checkScrolling(app.window, list, origin, output);
    send(control(app.window, 107), BM_CLICK);
    app.assertCleanExit();
    return 0;
}
} // namespace
int wmain(int argc, wchar_t **argv) {
    try {
        require(argc == 2 || argc == 3, "usage: transparency app.exe [screenshot-directory]");
        fs::path output;
        if (argc == 3)
            output = fs::absolute(argv[2]);
        else {
            const DWORD size = GetEnvironmentVariableW(L"DESKTOP_TODO_VISUAL_OUTPUT", nullptr, 0);
            if (size) {
                std::wstring value(size, L'\0');
                const DWORD length = GetEnvironmentVariableW(L"DESKTOP_TODO_VISUAL_OUTPUT", value.data(), size);
                require(length && length < size, "invalid screenshot directory");
                value.resize(length);
                output = fs::absolute(value);
            }
        }
        return run(fs::absolute(argv[1]), output);
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
