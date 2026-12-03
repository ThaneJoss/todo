// Exercise the real application across restarts in an isolated temporary database.
#include <windows.h>
#include <commctrl.h>
#include <sqlite3.h>
#include <memory>
#include <initializer_list>

#include <cwchar>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#include "menu_driver.h"

#include "gui_test_support.h"

namespace {

constexpr int kInput = 101, kAdd = 102, kList = 103, kDelete = 104;
constexpr int kClose = 107, kUndo = 108;

void pressKey(HWND control, WPARAM key) {
    const LPARAM scan = static_cast<LPARAM>(MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC)) << 16;
    require(PostMessageW(control, WM_KEYDOWN, key, scan | 1) &&
                PostMessageW(control, WM_KEYUP, key, scan | 0xC0000001),
            "could not post a key to the application");
}

HWND focusedControl(HWND window) {
    GUITHREADINFO info{sizeof(info)};
    require(GetGUIThreadInfo(GetWindowThreadProcessId(window, nullptr), &info),
            "could not inspect keyboard focus");
    return info.hwndFocus;
}

void tabTo(HWND root, HWND target) {
    for (int step = 0; step < 10; ++step) {
        const HWND before = focusedControl(root);
        if (before == target) return;
        pressKey(before ? before : root, VK_TAB);
        waitFor([&] { return focusedControl(root) != before; }, "Tab did not move the keyboard focus");
    }
    throw std::runtime_error("the task list is unreachable using Tab");
}

class ControlModifier {
  public:
    explicit ControlModifier(HWND target) : targetThread(GetWindowThreadProcessId(target, nullptr)) {
        // Change only the keyboard queue shared with our test process, not the user's global input.
        MSG msg{};
        PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);
        require(AttachThreadInput(GetCurrentThreadId(), targetThread, TRUE),
                "could not join the test input queue");
        if (GetKeyboardState(saved)) {
            BYTE pressed[256];
            CopyMemory(pressed, saved, sizeof(pressed));
            pressed[VK_CONTROL] |= 0x80;
            pressed[VK_LCONTROL] |= 0x80;
            if (SetKeyboardState(pressed)) return;
        }
        AttachThreadInput(GetCurrentThreadId(), targetThread, FALSE);
        throw std::runtime_error("could not set the test Control modifier");
    }
    ~ControlModifier() {
        SetKeyboardState(saved);
        AttachThreadInput(GetCurrentThreadId(), targetThread, FALSE);
    }

  private:
    DWORD targetThread;
    BYTE saved[256]{};
};

LRESULT count(HWND list) { return send(list, LVM_GETITEMCOUNT); }
LRESULT selected(HWND list) { return send(list, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED); }
enum Row { Heading = 0, Pending = 1, Completed = 2 };
constexpr wchar_t alpha[] = L"Alpha 交付检查 '中文'";
constexpr wchar_t bravo[] = L"Bravo 保存到下次";
constexpr wchar_t charlie[] = L"Charlie 计划";

void expectRows(HWND list, std::initializer_list<Row> rows) {
    waitFor(
        [&] {
            if (send(list, LVM_GETITEMCOUNT) != static_cast<LRESULT>(rows.size())) return false;
            int i = 0;
            for (Row row : rows)
                if (send(list, LVM_GETITEMSTATE, i++, LVIS_STATEIMAGEMASK) != INDEXTOSTATEIMAGEMASK(row))
                    return false;
            return true;
        },
        "visible native rows or group positions do not match the requested action");
}

void selectRow(HWND list, int row) {
    pressKey(list, VK_HOME);
    waitFor([&] { return selected(list) == 0; }, "Home did not select the first row");
    for (int next = 1; next <= row; ++next) {
        pressKey(list, VK_DOWN);
        waitFor([&] { return selected(list) == next; }, "Down did not select the requested row");
    }
}

// Resolve a displayed index to the actual persisted task through the operation
// being tested. Read only our temporary database, closing the statement before
// the next UI interaction so the application can write normally.
int taskState(const fs::path &file, const wchar_t *title) {
    sqlite3 *raw = nullptr;
    const int opened = sqlite3_open_v2(file.u8string().c_str(), &raw, SQLITE_OPEN_READONLY, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    require(opened == SQLITE_OK, "cannot read the isolated task database");
    sqlite3_stmt *query = nullptr;
    require(sqlite3_prepare_v2(db.get(), "SELECT done FROM tasks WHERE title=?1", -1, &query, nullptr) ==
                SQLITE_OK,
            "cannot inspect a saved task");
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(query, sqlite3_finalize);
    require(sqlite3_bind_text16(query, 1, title, -1, SQLITE_STATIC) == SQLITE_OK, "cannot bind task title");
    const int rc = sqlite3_step(query);
    require(rc == SQLITE_ROW || rc == SQLITE_DONE, "could not read saved task state");
    return rc == SQLITE_ROW ? sqlite3_column_int(query, 0) : -1;
}

POINT rowPoint(HWND list, int row) {
    RECT r{};
    GetClientRect(list, &r);
    const auto page = send(list, LVM_GETCOUNTPERPAGE);
    require(page > 0, "task list has no visible rows");
    // Regressions below use at most four rows. Estimate the center of the row
    // from the native viewport; two adjacent half-row margins absorb the remainder.
    return {MulDiv(30, GetDpiForWindow(list), 96), LONG((2 * row + 1) * r.bottom / (2 * page))};
}

void clickRow(HWND list, int row) {
    const auto p = rowPoint(list, row);
    const LPARAM location = MAKELPARAM(p.x, p.y);
    send(list, WM_LBUTTONDOWN, MK_LBUTTON, location);
    send(list, WM_LBUTTONUP, 0, location);
}

void expectModeMenu(HWND target, POINT p, int expected) {
    HWND popup = menu_test::open(target, p);
    require(popup != nullptr, "right-click on empty widget space did not open a popup");
    int mode = menu_test::checkedMode(popup);
    if (mode == menu_test::unknownMode) {
        // Wine can expose the popup HWND without its entries. Select a different
        // mode through that exact popup and check the resulting real window style.
        const HWND root = GetAncestor(target, GA_ROOT);
        const int choice = expected == 2 ? 0 : 2;
        menu_test::pressMenuKey(popup, VK_HOME);
        for (int i = 0; i < choice; ++i)
            menu_test::pressMenuKey(popup, VK_DOWN);
        menu_test::pressMenuKey(popup, VK_RETURN);
        require(menu_test::waitClosed(GetWindowThreadProcessId(root, nullptr), 2500),
                "context menu did not close");
        waitFor([&] { return bool(GetWindowLongPtrW(root, GWL_EXSTYLE) & WS_EX_TOPMOST) == (choice == 2); },
                "blank area opened a popup unrelated to window modes");
        selectWindowMode(root, expected);
        waitFor([&] { return bool(GetWindowLongPtrW(root, GWL_EXSTYLE) & WS_EX_TOPMOST) == (expected == 2); },
                "could not restore window mode after checking popup");
        return;
    }
    menu_test::dismiss(popup);
    require(mode == expected, "native popup did not mark the current window mode");
}

void checkModes(HWND root, HWND list, HWND input) {
    const UINT dpi = GetDpiForWindow(root);
    const POINT strip{MulDiv(20, dpi, 96), MulDiv(12, dpi, 96)};
    RECT bounds{};
    GetClientRect(list, &bounds);
    const POINT emptyList{bounds.right / 2, bounds.bottom - 6};
    selectWindowMode(root, 0);
    waitFor(
        [&] { return !GetWindow(root, GW_OWNER) && !(GetWindowLongPtrW(root, GWL_EXSTYLE) & WS_EX_TOPMOST); },
        "ordinary mode did not restore the unowned non-topmost window");
    expectModeMenu(root, strip, 0);
    expectModeMenu(list, emptyList, 0);
    HWND taskPopup = menu_test::open(list, rowPoint(list, 0), 300);
    if (taskPopup) {
        int mode = menu_test::checkedMode(taskPopup);
        menu_test::dismiss(taskPopup);
        require(mode == -1, "right-click on a task opened an unexpected menu");
    }
    send(input, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"编辑菜单"));
    send(input, EM_SETSEL, 0, 0);
    HWND editorPopup = menu_test::open(input, {4, 4});
    require(editorPopup != nullptr, "right-click on the native edit did not open a menu");
    bool editMenu = menu_test::isEditMenu(editorPopup);
    if (!editMenu && menu_test::checkedMode(editorPopup) == menu_test::unknownMode) {
        // The standard Wine edit menu ends with Select All. Observe the actual EDIT selection.
        menu_test::pressMenuKey(editorPopup, VK_END);
        menu_test::pressMenuKey(editorPopup, VK_RETURN);
        require(menu_test::waitClosed(GetWindowThreadProcessId(root, nullptr), 2500),
                "edit popup failed to close");
        waitFor(
            [&] {
                const auto range = send(input, EM_GETSEL);
                return LOWORD(range) == 0 && HIWORD(range) == 4;
            },
            "native edit menu did not select its text");
        editMenu = true;
    } else {
        menu_test::dismiss(editorPopup);
    }
    send(input, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L""));
    require(editMenu, "native edit context menu was replaced");

    selectWindowMode(root, 2);
    waitFor([&] { return (GetWindowLongPtrW(root, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; },
            "topmost mode did not raise the window");
    expectModeMenu(list, emptyList, 2);
    selectWindowMode(root, 1);
    HWND popup = menu_test::open(root, strip);
    require(popup != nullptr, "could not inspect the result of desktop embedding");
    int mode = menu_test::checkedMode(popup);
    menu_test::dismiss(popup);
    const bool top = (GetWindowLongPtrW(root, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (GetWindow(root, GW_OWNER))
        require(!top && (mode == 1 || mode == menu_test::unknownMode),
                "desktop owner and mode selection disagree");
    else
        require(top && (mode == 2 || mode == menu_test::unknownMode),
                "failed desktop embedding did not retain topmost mode");
    selectWindowMode(root, 0);
    waitFor(
        [&] { return !GetWindow(root, GW_OWNER) && !(GetWindowLongPtrW(root, GWL_EXSTYLE) & WS_EX_TOPMOST); },
        "could not restore ordinary window mode");
}

void run(const fs::path &exe) {
    TestDirectory data;
    require(SetEnvironmentVariableW(L"DESKTOP_TODO_TEST_DATA_DIR", data.path.c_str()) != FALSE,
            "could not set the test database directory");
    const auto file = data.path / L"tasks.sqlite3";
    for (int launch = 1; launch <= 3; ++launch) {
        TestProcess app(exe);
        app.waitForWindow();
        require(fs::is_regular_file(file), "application did not use the temporary database");
        const HWND list = control(app.window, kList), input = control(app.window, kInput);
        if (launch == 1) {
            expectRows(list, {});
            const auto enter = [&](const wchar_t *title, bool keyboard) {
                send(input, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(title));
                if (keyboard)
                    pressKey(input, VK_RETURN);
                else
                    send(control(app.window, kAdd), BM_CLICK);
            };
            enter(L"   ", false);
            expectRows(list, {});
            enter(alpha, false);
            expectRows(list, {Pending});
            enter(bravo, true);
            expectRows(list, {Pending, Pending});
            enter(charlie, false);
            expectRows(list, {Pending, Pending, Pending});
            require(focusedControl(app.window) == input, "adding tasks lost edit focus");
            tabTo(app.window, list);
            // A fast second hit lands at the same physical checkbox after the completed
            // task moves away. It must not complete the next task that moved up.
            const POINT check = rowPoint(list, 1);
            const LPARAM checkAt = MAKELPARAM(check.x, check.y);
            clickRow(list, 1);
            expectRows(list, {Pending, Pending, Heading});
            send(list, WM_LBUTTONDBLCLK, MK_LBUTTON, checkAt);
            send(list, WM_LBUTTONUP, 0, checkAt);
            selectRow(list, 0); // A queued navigation key lets pending list notifications finish.
            require(taskState(file, bravo) == 1 && taskState(file, charlie) == 0,
                    "double-click completed the task that moved into the original row");
            expectRows(list, {Pending, Pending, Heading});
            selectRow(list, 1);
            pressKey(list, VK_SPACE);
            expectRows(list, {Pending, Heading});
            require(taskState(file, charlie) == 1, "filtered list no longer maps to the original task");
            selectRow(list, 1);
            pressKey(list, VK_RETURN);
            expectRows(list, {Pending, Heading, Completed, Completed});
            checkModes(app.window, list, input);
        } else if (launch == 2) {
            expectRows(list, {Pending, Heading, Completed, Completed});
            tabTo(app.window, list);
            selectRow(list, 2);
            pressKey(list, VK_SPACE);
            expectRows(list, {Pending, Pending, Heading, Completed});
            require(taskState(file, bravo) == 0 && taskState(file, charlie) == 1,
                    "expanded completion order was not stable by task ID");
            selectRow(list, 1);
            pressKey(list, VK_DELETE);
            expectRows(list, {Pending, Heading, Completed});
            require(taskState(file, bravo) == -1 && taskState(file, alpha) == 0,
                    "Delete removed the wrong pending task");
            require(focusedControl(app.window) == list && selected(list) >= 0,
                    "Delete lost adjacent selection or focus");
            HWND undo = control(app.window, kUndo);
            require(IsWindowVisible(undo) && IsWindowEnabled(undo), "Undo button is unavailable");
            {
                ControlModifier modifier(list);
                pressKey(list, 'Z');
                expectRows(list, {Pending, Pending, Heading, Completed});
            }
            require(taskState(file, bravo) == 0, "Ctrl+Z failed to restore pending task");
            selectRow(list, 0);
            pressKey(list, VK_SPACE);
            expectRows(list, {Pending, Heading, Completed, Completed});
            selectRow(list, 2);
            send(control(app.window, kDelete), BM_CLICK);
            expectRows(list, {Pending, Heading, Completed});
            require(taskState(file, alpha) == -1 && taskState(file, charlie) == 1,
                    "completed task sort ignored original ID");
            send(undo, BM_CLICK);
            expectRows(list, {Pending, Heading, Completed, Completed});
            require(taskState(file, alpha) == 1, "Undo lost a completed task's saved state");
            clickRow(list, 1);
            expectRows(list, {Pending, Heading});
        } else {
            expectRows(list, {Pending, Heading});
            require(taskState(file, alpha) == 1 && taskState(file, bravo) == 0 && taskState(file, charlie) == 1,
                    "persisted tasks do not match restored group");
            tabTo(app.window, list);
            selectRow(list, 1);
            pressKey(list, VK_SPACE);
            expectRows(list, {Pending, Heading, Completed, Completed});
            selectRow(list, 0);
            pressKey(list, VK_SPACE);
            expectRows(list, {Heading, Completed, Completed, Completed});
            selectRow(list, 0);
            require(!IsWindowEnabled(control(app.window, kDelete)), "group heading can be deleted");
            pressKey(list, VK_DELETE);
            for (int i = 3; i > 0; --i) {
                selectRow(list, i);
                pressKey(list, VK_DELETE);
                waitFor([&] { return count(list) == (i == 1 ? 0 : i); },
                        "could not delete the final completed items");
            }
            require(focusedControl(app.window) == input, "deleting every task did not focus the input");
            send(control(app.window, kUndo), BM_CLICK);
            expectRows(list, {Heading, Completed});
            require(taskState(file, alpha) == 1, "undo after deleting the last task restored the wrong item");
        }
        send(control(app.window, kClose), BM_CLICK);
        app.assertCleanExit();
    }
}
} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        require(argc == 2, "usage: desktop_todo_ui_smoke.exe <path to DesktopTodo.exe>");
        run(fs::absolute(argv[1]));
        std::cout << "Passed keyboard entry, focus, check, delete, undo, persistence, mode menu and exit.\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "UI smoke test failed: " << error.what() << '\n';
        return 1;
    }
}
