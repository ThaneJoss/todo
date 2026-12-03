#pragma once
#include <windows.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <cstdio>
#include <cwchar>
#include <memory>
#include <string>
#include <vector>

// Used only by the test process, inside its already-initialized COM apartment.
class CiWallpaperFixture {
public:
    CiWallpaperFixture() = default;
    CiWallpaperFixture(const CiWallpaperFixture&) = delete;
    CiWallpaperFixture& operator=(const CiWallpaperFixture&) = delete;
    ~CiWallpaperFixture() { restore(); }

    bool prepare() {
        if (changed_) return true;
        if (!env(L"GITHUB_ACTIONS", L"true") || !env(L"RUNNER_ENVIRONMENT", L"github-hosted") ||
            !env(L"DESKTOP_TODO_WALLPAPER_FIXTURE", L"1"))
            return readOnly("hosted, opt-in CI environment is absent");
        if (!GetShellWindow() || GetSystemMetrics(SM_REMOTESESSION) || GetSystemMetrics(SM_CMONITORS) != 1)
            return readOnly("a single local interactive monitor is required");

        DWORD bytes = sizeof(oldType_);
        const auto status = RegGetValueW(HKEY_CURRENT_USER, key, L"BackgroundType", RRF_RT_REG_DWORD, nullptr,
                                         &oldType_, &bytes);
        hadType_ = status == ERROR_SUCCESS;
        if ((!hadType_ && status != ERROR_FILE_NOT_FOUND && status != ERROR_PATH_NOT_FOUND) ||
            (hadType_ && oldType_ > 1))
            return readOnly("the original background is neither a restorable picture nor a solid color");
        if (FAILED(CoCreateInstance(__uuidof(DesktopWallpaper), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&shell_))))
            return readOnly("IDesktopWallpaper is unavailable");
        DESKTOP_SLIDESHOW_STATE slides{};
        DESKTOP_WALLPAPER_POSITION position{};
        UINT monitors{};
        if (FAILED(shell_->GetStatus(&slides)) || (slides & (DSS_SLIDESHOW | DSS_DISABLED_BY_REMOTE_SESSION)) ||
            FAILED(shell_->GetPosition(&position)) || position == DWPOS_TILE || position == DWPOS_SPAN ||
            FAILED(shell_->GetMonitorDevicePathCount(&monitors)) || monitors != 1)
            return readOnly("unsupported layout, slideshow, or stale monitor");
        wchar_t* raw{};
        if (FAILED(shell_->GetMonitorDevicePathAt(0, &raw)) || !raw) return readOnly("no monitor ID");
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> monitor(raw, CoTaskMemFree);
        RECT bounds{};
        if (shell_->GetMonitorRECT(monitor.get(), &bounds) != S_OK) return readOnly("monitor is disconnected");
        raw = nullptr;
        const HRESULT got = shell_->GetWallpaper(monitor.get(), &raw);
        std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> old(raw, CoTaskMemFree);
        if (FAILED(got)) return readOnly("original wallpaper could not be read");
        original_ = old ? old.get() : L"";
        if (!original_.empty() && !localPath(original_))
            return readOnly("original wallpaper cannot be restored from a local file");
        if (hadType_ && oldType_ == 1 && !original_.empty())
            return readOnly("solid-color preference disagrees with the shell's active picture");
        if (!makeBitmap()) return readOnly("temporary BMP could not be created");

        // SetWallpaper can update Explorer's preference too. Roll back even if
        // the shell reports a failure after installing part of the preference.
        changed_ = true;
        const DWORD picture = 0;
        if (FAILED(shell_->SetWallpaper(nullptr, file_.c_str())) ||
            RegSetKeyValueW(HKEY_CURRENT_USER, key, L"BackgroundType", REG_DWORD, &picture, sizeof(picture)) !=
                ERROR_SUCCESS) {
            restore();
            return readOnly("Explorer rejected the temporary picture");
        }
        // The production path queries the shell separately. Let Explorer publish
        // the per-monitor filename before the test takes its read-only snapshot.
        bool visible = false;
        for (int attempt = 0; attempt < 20 && !visible; ++attempt) {
            wchar_t* name{};
            const HRESULT result = shell_->GetWallpaper(monitor.get(), &name);
            visible = SUCCEEDED(result) && name && _wcsicmp(name, file_.c_str()) == 0;
            CoTaskMemFree(name);
            if (!visible) Sleep(50);
        }
        if (!visible) {
            restore();
            return readOnly("the shell did not publish the temporary picture");
        }
        std::puts("Wallpaper fixture: installed a temporary striped BMP on the hosted CI desktop");
        return true;
    }

private:
    static constexpr const wchar_t* key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Wallpapers";
    Microsoft::WRL::ComPtr<IDesktopWallpaper> shell_;
    std::wstring original_, file_;
    DWORD oldType_{};
    bool hadType_{}, changed_{};

    static bool env(const wchar_t* name, const wchar_t* expected) {
        wchar_t value[40]{};
        const DWORD n = GetEnvironmentVariableW(name, value, 40);
        return n && n < 40 && wcscmp(value, expected) == 0;
    }
    static bool readOnly(const char* reason) {
        std::printf("Wallpaper fixture: read-only (%s)\n", reason);
        return false;
    }
    static bool localPath(const std::wstring& path) {
        if (path.size() < 3 || path[1] != L':' || path[2] != L'\\') return false;
        const wchar_t drive[] = {path[0], L':', L'\\', 0};
        if (GetDriveTypeW(drive) != DRIVE_FIXED) return false;
        for (size_t start = 3; start < path.size();) {
            size_t end = path.find(L'\\', start);
            const DWORD attr = GetFileAttributesW(path.substr(0, end).c_str());
            if (attr == INVALID_FILE_ATTRIBUTES ||
                (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)))
                return false;
            if (end == std::wstring::npos) break;
            start = end + 1;
        }
        return true;
    }
    bool makeBitmap() {
        wchar_t temp[MAX_PATH]{}, guid[40]{};
        GUID id{};
        const DWORD length = GetTempPathW(MAX_PATH, temp);
        if (!length || length >= MAX_PATH || !localPath(temp) || FAILED(CoCreateGuid(&id)) ||
            !StringFromGUID2(id, guid, 40))
            return false;
        const std::wstring path = std::wstring(temp) + L"DesktopTodo-" + guid + L".bmp";
        constexpr DWORD width = 512, height = 384;
        BITMAPINFOHEADER info{};
        info.biSize = sizeof(info);
        info.biWidth = width;
        info.biHeight = height;
        info.biPlanes = 1;
        info.biBitCount = 24;
        std::vector<BYTE> pixels(width * height * 3);
        // Broad diagonal bands with linear transitions stay comparable under
        // both WIC and GDI+ resampling, even on differently sized monitors.
        for (DWORD y = 0; y < height; ++y) {
            for (DWORD x = 0; x < width; ++x) {
                const int phase = (x + y / 2) % 144;
                const int wave = phase < 72 ? phase : 144 - phase;
                BYTE* p = &pixels[(y * width + x) * 3];
                p[0] = static_cast<BYTE>(222 - 2 * wave);
                p[1] = static_cast<BYTE>(70 + wave);
                p[2] = static_cast<BYTE>(44 + 2 * wave);
            }
        }
        BITMAPFILEHEADER bmp{};
        bmp.bfType = 0x4d42;
        bmp.bfOffBits = sizeof(bmp) + sizeof(info);
        bmp.bfSize = bmp.bfOffBits + static_cast<DWORD>(pixels.size());
        HANDLE handle =
            CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        file_ = path;
        const auto write = [&](const void* data, DWORD size) {
            DWORD written{};
            return WriteFile(handle, data, size, &written, nullptr) && written == size;
        };
        const bool complete = write(&bmp, sizeof(bmp)) && write(&info, sizeof(info)) &&
                              write(pixels.data(), static_cast<DWORD>(pixels.size()));
        return CloseHandle(handle) && complete;
    }
    void restore() {
        if (changed_) {
            const bool restored =
                original_.empty() ? SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, const_cast<wchar_t*>(L""),
                                                          SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE
                                  : SUCCEEDED(shell_->SetWallpaper(nullptr, original_.c_str()));
            const auto result = hadType_ ? RegSetKeyValueW(HKEY_CURRENT_USER, key, L"BackgroundType", REG_DWORD,
                                                           &oldType_, sizeof(oldType_))
                                         : RegDeleteKeyValueW(HKEY_CURRENT_USER, key, L"BackgroundType");
            if (!restored || (result != ERROR_SUCCESS && !(result == ERROR_FILE_NOT_FOUND && !hadType_)))
                std::fputs("Wallpaper fixture: could not fully restore Explorer settings\n", stderr);
            changed_ = false;
        }
        if (!file_.empty()) {
            if (!DeleteFileW(file_.c_str()))
                std::fputs("Wallpaper fixture: cannot remove temporary BMP\n", stderr);
            file_.clear();
        }
    }
};
