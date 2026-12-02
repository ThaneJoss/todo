// Exercise the real application across restarts in an isolated temporary database.
#include <windows.h>
#include <commctrl.h>

#include <cwchar>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#include "menu_driver.h"

namespace fs = std::filesystem;
namespace {

constexpr int kInput = 101, kAdd = 102, kList = 103, kDelete = 104;
constexpr int kMode = 105, kStatus = 106, kClose = 107, kUndo = 108;

void require(bool ok, const char* description) {
    if (!ok) throw std::runtime_error(description);
}

class TestDirectory {
public:
    fs::path path;

    TestDirectory() {
        const auto base = fs::temp_directory_path();
        const auto prefix = L"DesktopTodo-smoke-" + std::to_wstring(GetCurrentProcessId()) + L"-";
        for (unsigned i = 0; i < 100; ++i) {
            path = base / (prefix + std::to_wstring(GetTickCount64() + i));
            if (fs::create_directory(path)) return;
        }
        throw std::runtime_error("could not create a unique temporary directory");
    }

    ~TestDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
        if (error) std::cerr << "Could not remove temporary test directory: " << error.message() << '\n';
    }
};

struct WindowSearch { DWORD pid; HWND window; };

BOOL CALLBACK findWindow(HWND hwnd, LPARAM param) {
    auto& search = *reinterpret_cast<WindowSearch*>(param);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != search.pid || !IsWindowVisible(hwnd)) return TRUE;
    wchar_t name[128] = {};
    GetClassNameW(hwnd, name, 128);
    if (wcscmp(name, L"DesktopTodoNativeWindow") != 0) return TRUE;
    search.window = hwnd;
    return FALSE;
}

class TestProcess {
public:
    explicit TestProcess(const fs::path& exe) {
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        PROCESS_INFORMATION info{};
        require(CreateProcessW(exe.c_str(), nullptr, nullptr, nullptr, FALSE, 0,
                               nullptr, nullptr, &startup, &info) != FALSE, "could not launch the application");
        CloseHandle(info.hThread);
        process = info.hProcess;
        pid = info.dwProcessId;
    }

    ~TestProcess() {
        if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT) {
            // On failure, clean up only the process created by this test.
            if (window) PostMessageW(window, WM_CLOSE, 0, 0);
            if (WaitForSingleObject(process, 1000) == WAIT_TIMEOUT) {
                TerminateProcess(process, 1);
                WaitForSingleObject(process, 3000);
            }
        }
        CloseHandle(process);
    }

    void waitForWindow() {
        WindowSearch search{pid, nullptr};
        const auto deadline = GetTickCount64() + 10000;
        do {
            require(WaitForSingleObject(process, 0) == WAIT_TIMEOUT, "application exited before showing its window");
            EnumWindows(findWindow, reinterpret_cast<LPARAM>(&search));
            if (search.window) {
                window = search.window;
                return;
            }
            Sleep(30);
        } while (GetTickCount64() < deadline);
        throw std::runtime_error("application window was not shown");
    }

    void assertCleanExit() const {
        require(WaitForSingleObject(process, 5000) == WAIT_OBJECT_0, "Close button did not terminate the application");
        DWORD result;
        require(GetExitCodeProcess(process, &result) && result == 0, "application returned a failure code");
    }

    HWND window{};

private:
    HANDLE process{};
    DWORD pid{};
};

LRESULT send(HWND hwnd, UINT message, WPARAM w = 0, LPARAM l = 0) {
    DWORD_PTR result = 0;
    require(SendMessageTimeoutW(hwnd, message, w, l, SMTO_ABORTIFHUNG | SMTO_BLOCK, 3000, &result) != 0,
            "a window control stopped responding");
    return static_cast<LRESULT>(result);
}

HWND control(HWND parent, int id) {
    HWND child = GetDlgItem(parent, id);
    require(child != nullptr, "a required widget control was missing");
    return child;
}

template <typename Predicate>
void waitFor(Predicate matches, const char* failure) {
    const auto deadline = GetTickCount64() + 3000;
    while (!matches()) {
        require(GetTickCount64() < deadline, failure);
        Sleep(15);
    }
}

std::wstring windowText(HWND control) {
    wchar_t text[512]{};
    send(control, WM_GETTEXT, 512, reinterpret_cast<LPARAM>(text));
    return text;
}

std::string diagnosticText(HWND window) {
    const auto value = windowText(window);
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    if (size) WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}

void checkModes(HWND window) {
    HWND button = control(window, kMode), status = control(window, kStatus);
    const std::wstring normal = L"窗口模式：普通窗口", top = L"窗口模式：置顶", desktop = L"窗口模式：嵌入桌面";
    const auto choose = [&](int mode) {
        selectWindowMode(button, mode);
        std::cout << "mode=" << mode << " label=" << diagnosticText(button) << " status=" << diagnosticText(status)
                  << " owner=" << GetWindow(window, GW_OWNER) << " style=" << GetWindowLongPtrW(window, GWL_EXSTYLE) << std::endl;
    };
    choose(0);
    waitFor([&] { return windowText(button) == normal; }, "could not choose ordinary mode");
    HWND initialOwner = GetWindow(window, GW_OWNER);
    choose(2);
    waitFor([&] { return windowText(button) == top && (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST); },
            "topmost menu item did not set the accessible label and window style");
    const auto oldStatus = windowText(status);
    choose(1);
    waitFor([&] { return windowText(button) == desktop || windowText(status) != oldStatus; },
            "desktop action did not update the mode or report a failure");
    if (windowText(button) == desktop) {
        require(GetWindow(window, GW_OWNER) && !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST),
                "embedded window did not gain an owner and leave the topmost layer");
        std::cout << "Desktop mode used the available desktop host.\n";
    } else {
        require(windowText(button) == top && (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) &&
                !windowText(status).empty(), "desktop failure did not preserve the previous topmost mode");
        std::cout << "Desktop mode reported an unavailable host and retained the previous mode.\n";
    }
    choose(0);
    waitFor([&] {
        return windowText(button) == normal && !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) &&
               GetWindow(window, GW_OWNER) == initialOwner;
    }, "ordinary mode did not restore the original owner and window style");
}

void pressKey(HWND control, WPARAM key) {
    const LPARAM scan = static_cast<LPARAM>(MapVirtualKeyW(static_cast<UINT>(key), MAPVK_VK_TO_VSC)) << 16;
    require(PostMessageW(control, WM_KEYDOWN, key, scan | 1) && PostMessageW(control, WM_KEYUP, key, scan | 0xC0000001),
            "could not post a key to the application");
}

HWND focusedControl(HWND window) {
    GUITHREADINFO info{sizeof(info)};
    require(GetGUIThreadInfo(GetWindowThreadProcessId(window, nullptr), &info), "could not inspect keyboard focus");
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
        require(AttachThreadInput(GetCurrentThreadId(), targetThread, TRUE), "could not join the test input queue");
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
bool checked(HWND list, int index) {
    return send(list, LVM_GETITEMSTATE, index, LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2);
}

void checkDeletionAndUndo(HWND window, HWND list) {
    HWND input = control(window, kInput), undo = control(window, kUndo);
    require(count(list) == 2 && checked(list, 0), "restart did not restore tasks and checked state");
    tabTo(window, list);
    pressKey(list, VK_HOME);
    waitFor([&] { return selected(list) == 0; }, "Home did not select the first task");
    pressKey(list, VK_DELETE);
    waitFor([&] { return count(list) == 1; }, "Delete did not remove the selected task");
    require(!checked(list, 0) && selected(list) == 0 && focusedControl(window) == list,
            "deleting a row did not keep the adjacent row selected and focused");
    require(IsWindowVisible(undo) && IsWindowEnabled(undo), "the Undo button is unavailable after deletion");
    {
        ControlModifier ctrl(list);
        pressKey(list, 'Z');
        waitFor([&] { return count(list) == 2; }, "Ctrl+Z did not restore the deleted task");
    }
    require(checked(list, 0), "Undo lost the task's original order or completed state");

    pressKey(list, VK_END);
    waitFor([&] { return selected(list) == 1; }, "End did not select the last task");
    send(control(window, kDelete), BM_CLICK);
    require(count(list) == 1 && selected(list) == 0, "Delete button did not select the remaining task");
    pressKey(list, VK_DELETE);
    waitFor([&] { return count(list) == 0 && focusedControl(window) == input; },
            "deleting the last task did not return focus to the entry");
    send(undo, BM_CLICK);
    require(count(list) == 1 && checked(list, 0), "Undo button did not restore the last task");
}

void run(const fs::path& exe) {
    TestDirectory data;
    require(SetEnvironmentVariableW(L"DESKTOP_TODO_TEST_DATA_DIR", data.path.c_str()) != FALSE,
            "could not set the test database directory");

    for (int launch = 1; launch <= 3; ++launch) {
        TestProcess app(exe);
        app.waitForWindow();
        // If the binary does not implement isolation, stop before issuing any edit.
        require(fs::is_regular_file(data.path / "tasks.sqlite3"), "application did not use the temporary database");
        HWND list = control(app.window, kList);
        if (launch == 1) {
            HWND input = control(app.window, kInput);
            HWND add = control(app.window, kAdd);
            require(send(list, LVM_GETITEMCOUNT) == 0, "new database is not empty");
            const auto type = [&](const wchar_t* title) {
                send(input, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(title));
            };
            type(L"   ");
            send(add, BM_CLICK);
            require(send(list, LVM_GETITEMCOUNT) == 0, "blank task was accepted");
            type(L"交付检查 '中文'");
            send(add, BM_CLICK);
            require(send(list, LVM_GETITEMCOUNT) == 1, "Add button did not append a task");
            type(L"保存到下次");
            pressKey(input, VK_RETURN);
            waitFor([&] { return count(list) == 2; }, "Enter did not append a second task");
            require(focusedControl(app.window) == input, "adding a task did not keep the input focused");
            tabTo(app.window, list);
            pressKey(list, VK_HOME);
            pressKey(list, VK_SPACE);
            waitFor([&] { return checked(list, 0); }, "Space did not mark the first task complete");
            checkModes(app.window);
        } else if (launch == 2) {
            checkDeletionAndUndo(app.window, list);
        } else {
            require(count(list) == 1 && checked(list, 0), "undo did not survive an application restart");
        }
        send(control(app.window, kClose), BM_CLICK);
        app.assertCleanExit();
    }
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        require(argc == 2, "usage: desktop_todo_ui_smoke.exe <path to DesktopTodo.exe>");
        run(fs::absolute(argv[1]));
        std::cout << "Passed keyboard entry, focus, check, delete, undo, persistence, mode menu and exit.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "UI smoke test failed: " << error.what() << '\n';
        return 1;
    }
}
