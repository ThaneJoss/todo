#pragma once

#include <windows.h>
#include <cwchar>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
namespace {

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

} // namespace
