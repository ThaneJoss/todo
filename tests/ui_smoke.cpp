// Run a fresh copy of the real application twice, using its own temporary database.
#include <windows.h>
#include <commctrl.h>

#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
namespace {

constexpr int kInput = 101, kAdd = 102, kList = 103, kDelete = 104;
constexpr int kMode = 105, kStatus = 106, kClose = 107;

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

void chooseMode(HWND window, HWND combo, int index) {
    require(send(combo, CB_SETCURSEL, index) == index, "could not select window mode");
    send(window, WM_COMMAND, MAKEWPARAM(kMode, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
}

void checkModes(HWND window) {
    HWND combo = control(window, kMode);
    chooseMode(window, combo, 0);
    HWND initialOwner = GetWindow(window, GW_OWNER);
    chooseMode(window, combo, 2);
    require(send(combo, CB_GETCURSEL) == 2 && (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST),
            "topmost mode did not set the window style");
    chooseMode(window, combo, 0);
    require(send(combo, CB_GETCURSEL) == 0 && !(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST),
            "ordinary mode did not clear the window style");
    chooseMode(window, combo, 1);
    const auto selected = send(combo, CB_GETCURSEL);
    wchar_t feedback[512] = {};
    send(control(window, kStatus), WM_GETTEXT, 512, reinterpret_cast<LPARAM>(feedback));
    if (selected == 1) {
        require(GetWindow(window, GW_OWNER) != nullptr, "desktop mode did not assign an owner");
        std::cout << "Desktop mode used the available desktop host.\n";
    } else {
        require(selected == 0 && feedback[0] && !wcsstr(feedback, L"项待办"),
                "desktop mode did not retain the previous mode and explain the failure");
        std::cout << "Desktop mode reported that the host was unavailable.\n";
    }
    chooseMode(window, combo, 0);
    require(GetWindow(window, GW_OWNER) == initialOwner, "returning to ordinary mode did not restore the owner");
}

void clickFirstRow(HWND list, bool checkbox) {
    // The list has no header. Scale the first row click for the actual window DPI.
    const UINT dpi = GetDpiForWindow(list);
    const auto point = MAKELPARAM(MulDiv(checkbox ? 9 : 60, dpi, 96), MulDiv(8, dpi, 96));
    send(list, WM_LBUTTONDOWN, MK_LBUTTON, point);
    send(list, WM_LBUTTONUP, 0, point);
}

void run(const fs::path& exe) {
    TestDirectory data;
    require(SetEnvironmentVariableW(L"DESKTOP_TODO_TEST_DATA_DIR", data.path.c_str()) != FALSE,
            "could not set the test database directory");

    for (int launch = 1; launch <= 2; ++launch) {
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
            require(PostMessageW(input, WM_KEYDOWN, VK_RETURN, 0) != FALSE, "could not post the Enter key");
            PostMessageW(input, WM_KEYUP, VK_RETURN, 0);
            const auto deadline = GetTickCount64() + 3000;
            while (send(list, LVM_GETITEMCOUNT) != 2 && GetTickCount64() < deadline) Sleep(20);
            require(send(list, LVM_GETITEMCOUNT) == 2, "Enter did not append a second task");
            clickFirstRow(list, true);
            require(send(list, LVM_GETITEMSTATE, 0, LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2),
                    "checkbox did not mark the first task complete");
            checkModes(app.window);
        } else {
            require(send(list, LVM_GETITEMCOUNT) == 2 &&
                    send(list, LVM_GETITEMSTATE, 0, LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2),
                    "restart did not restore the tasks and checked state");
            HWND erase = control(app.window, kDelete);
            clickFirstRow(list, false);
            require(IsWindowEnabled(erase) != FALSE, "selecting a task did not enable Delete");
            send(erase, BM_CLICK);
            require(send(list, LVM_GETITEMCOUNT) == 1 &&
                    send(list, LVM_GETITEMSTATE, 0, LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(1),
                    "Delete did not preserve the remaining unchecked task");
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
        std::cout << "Passed task entry, check, delete, persistence, window modes and exit.\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "UI smoke test failed: " << error.what() << '\n';
        return 1;
    }
}
