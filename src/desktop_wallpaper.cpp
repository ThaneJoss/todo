#define NOMINMAX
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include "desktop_wallpaper.h"
#include "desktop_mode.h"
#include <shobjidl.h>
#include <commctrl.h>
#include <wincodec.h>
#include <oleacc.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <memory>
#include <string>

namespace {
using Microsoft::WRL::ComPtr;

bool desktopHost(HWND window, DWORD shellPid) {
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    wchar_t name[32]{};
    return pid == shellPid && GetClassNameW(window, name, 32) &&
           (!wcscmp(name, L"Progman") || !wcscmp(name, L"WorkerW"));
}

bool overlaps(HWND window, const RECT& area) {
    if (!IsWindowVisible(window) || IsIconic(window)) return false;
    RECT bounds{}, intersection{};
    return !GetWindowRect(window, &bounds) || IntersectRect(&intersection, &bounds, &area);
}

struct DesktopScene {
    DWORD shellPid;
    RECT area;
    bool obstructed = false;
};

BOOL CALLBACK inspectDesktopChild(HWND child, LPARAM data) {
    auto& scene = *reinterpret_cast<DesktopScene*>(data);
    DWORD pid{};
    GetWindowThreadProcessId(child, &pid);
    if (pid != scene.shellPid && overlaps(child, scene.area)) scene.obstructed = true;
    return !scene.obstructed;
}

BOOL CALLBACK inspectDesktopHost(HWND window, LPARAM data) {
    auto& scene = *reinterpret_cast<DesktopScene*>(data);
    // Wallpaper engines may place a foreign child in a separate WorkerW
    // underneath the icons. That surface is not the configured static image.
    if (desktopHost(window, scene.shellPid) && overlaps(window, scene.area))
        EnumChildWindows(window, inspectDesktopChild, data);
    return !scene.obstructed;
}

bool exposesDesktop(HWND widget, const RECT& area, HWND& icons) {
    DWORD shellPid{}, iconPid{};
    GetWindowThreadProcessId(GetShellWindow(), &shellPid);
    if (!shellPid || GetSystemMetrics(SM_REMOTESESSION)) return false;
    icons = desktop_mode::DesktopIcons();
    if (!icons) return false;
    GetWindowThreadProcessId(icons, &iconPid);
    HWND host = GetAncestor(icons, GA_ROOT);
    HWND owner = GetWindow(widget, GW_OWNER);
    if (iconPid != shellPid || !desktopHost(host, shellPid) || !IsWindowVisible(host) ||
        (owner != host && owner != icons))
        return false;

    // Ask for each lower window explicitly. Other windows can move during the
    // query; an ambiguous or unusually long chain disables the optional lens.
    HWND lower = GetWindow(widget, GW_HWNDNEXT);
    for (unsigned checked = 0; lower && lower != host && checked < 4096; ++checked) {
        if (overlaps(lower, area)) return false;
        lower = GetWindow(lower, GW_HWNDNEXT);
    }
    if (lower != host) return false;
    DesktopScene scene{shellPid, area};
    return EnumWindows(inspectDesktopHost, reinterpret_cast<LPARAM>(&scene)) && !scene.obstructed;
}

bool pictureSelected() {
    // IDesktopWallpaper reports a file for Spotlight as well. Only accept an
    // explicit Picture choice; missing/unknown preferences remain transparent.
    DWORD type = 0, bytes = sizeof(type);
    return RegGetValueW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Wallpapers",
                        L"BackgroundType", RRF_RT_REG_DWORD, nullptr, &type, &bytes) == ERROR_SUCCESS &&
           type == 0;
}

bool localDrivePath(const std::wstring& path) {
    if (path.size() < 4 || !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path[1] != L':' || path[2] != L'\\')
        return false;
    wchar_t root[] = {path[0], L':', L'\\', 0};
    const UINT drive = GetDriveTypeW(root);
    return drive == DRIVE_FIXED || drive == DRIVE_REMOVABLE || drive == DRIVE_RAMDISK;
}

struct LocalFile {
    HANDLE handle = INVALID_HANDLE_VALUE;
    ~LocalFile() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
    bool open(const std::wstring& path) {
        if (!localDrivePath(path) || path.find(L'/', 3) != std::wstring::npos) return false;
        // Never hydrate placeholders or follow junctions into a network share.
        for (size_t start = 3; start < path.size();) {
            size_t end = path.find(L'\\', start);
            const auto part = path.substr(start, end == std::wstring::npos ? end : end - start);
            if (part.empty() || part == L"." || part == L"..") return false;
            const DWORD attr = GetFileAttributesW(path.substr(0, end).c_str());
            if (attr == INVALID_FILE_ATTRIBUTES ||
                (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_OFFLINE)))
                return false;
            if (end == std::wstring::npos) break;
            start = end + 1;
        }
        handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        wchar_t resolved[32768]{};
        DWORD n = GetFinalPathNameByHandleW(handle, resolved, 32768, FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        LARGE_INTEGER size{};
        return n && n < 32768 && !wcsncmp(resolved, L"\\\\?\\", 4) && localDrivePath(resolved + 4) &&
               GetFileSizeEx(handle, &size) && size.QuadPart > 0 && size.QuadPart <= 64LL * 1024 * 1024;
    }
};

struct Apartment {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Apartment() {
        if (SUCCEEDED(init)) CoUninitialize();
    }
};

bool listItemCount(HWND icons, DWORD_PTR& count) {
    return SendMessageTimeoutW(icons, LVM_GETITEMCOUNT, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 100, &count) &&
           count <= 512;
}

bool maskAccessible(IAccessible* object, VARIANT id, std::vector<RECT>& rects) {
    VARIANT state{};
    const bool hidden = object->get_accState(id, &state) == S_OK && state.vt == VT_I4 &&
                        (state.lVal & (STATE_SYSTEM_INVISIBLE | STATE_SYSTEM_OFFSCREEN));
    VariantClear(&state);
    if (hidden) return true;
    long x{}, y{}, w{}, h{};
    if (object->accLocation(&x, &y, &w, &h, id) != S_OK || w <= 0 || h <= 0) return false;
    RECT rect{x, y, x + w, y + h};
    InflateRect(&rect, 4, 4); // Include shadows outside the accessibility bounds.
    rects.push_back(rect);
    return true;
}

bool maskListChild(HWND icons, IAccessible* list, const VARIANT& entry, DWORD_PTR& items,
                   std::vector<RECT>& rects) {
    IAccessible* object = list;
    ComPtr<IAccessible> child;
    VARIANT id{};
    id.vt = VT_I4;
    if (entry.vt == VT_I4 && entry.lVal > CHILDID_SELF) {
        id.lVal = entry.lVal;
    } else if (entry.vt == VT_DISPATCH && entry.pdispVal &&
               SUCCEEDED(entry.pdispVal->QueryInterface(IID_PPV_ARGS(&child)))) {
        object = child.Get();
        id.lVal = CHILDID_SELF;
    } else {
        return false;
    }
    VARIANT role{};
    const long kind = object->get_accRole(id, &role) == S_OK && role.vt == VT_I4 ? role.lVal : 0;
    VariantClear(&role);
    if (kind == ROLE_SYSTEM_LISTITEM) {
        ++items;
        return maskAccessible(object, id, rects);
    }

    // Explorer can also enumerate a child HWND, e.g. its SysHeader32.
    // WindowFromAccessibleObject may return the entire list for a windowless
    // element. Only a distinct descendant HWND proves its drawing extent here.
    HWND control{};
    if (child && SUCCEEDED(WindowFromAccessibleObject(child.Get(), &control)) && IsChild(icons, control)) {
        if (!IsWindowVisible(control)) return true;
        RECT rect{};
        if (!GetWindowRect(control, &rect)) return false;
        if (!IsRectEmpty(&rect)) rects.push_back(rect);
        return true;
    }
    if (kind == ROLE_SYSTEM_COLUMNHEADER || kind == ROLE_SYSTEM_ROWHEADER || kind == ROLE_SYSTEM_SCROLLBAR)
        return maskAccessible(object, id, rects);
    return false;
}

bool desktopIconRects(HWND icons, std::vector<RECT>& rects) {
    rects.clear();
    if (!IsWindowVisible(icons)) return true;
    // Some accessibility proxies report zero children even for a populated
    // ListView. This scalar message requires no cross-process buffer.
    DWORD_PTR expected{};
    if (!listItemCount(icons, expected)) return false;
    Apartment apartment;
    if (FAILED(apartment.init) && apartment.init != RPC_E_CHANGED_MODE) return false;
    ComPtr<IAccessible> list;
    if (FAILED(AccessibleObjectFromWindow(icons, OBJID_CLIENT, IID_IAccessible,
                                          reinterpret_cast<void**>(list.GetAddressOf()))))
        return false;
    long count{};
    // The list can expose additional controls alongside its native icon items.
    if (list->get_accChildCount(&count) != S_OK || count < static_cast<long>(expected) || count > 576)
        return false;

    std::vector<VARIANT> children(count);
    long found{};
    bool known =
        !count || (AccessibleChildren(list.Get(), 0, count, children.data(), &found) == S_OK && found == count);
    DWORD_PTR items{};
    for (long i = 0; known && i < found; ++i)
        known = maskListChild(icons, list.Get(), children[i], items, rects);
    for (auto& item : children) VariantClear(&item);
    DWORD_PTR finalCount{};
    known = known && items == expected && listItemCount(icons, finalCount) && finalCount == expected;
    if (!known) rects.clear();
    return known;
}

using ShellString = std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)>;

bool standardOrientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> metadata;
    if (FAILED(frame->GetMetadataQueryReader(&metadata))) return true;
    PROPVARIANT value{};
    const HRESULT hr = metadata->GetMetadataByName(L"/app1/ifd/{ushort=274}", &value);
    const bool upright = FAILED(hr) || (value.vt == VT_UI2 && value.uiVal == 1);
    PropVariantClear(&value);
    return upright;
}
} // namespace

namespace glass {
bool DesktopWallpaper::load(const RECT& monitor) {
    if (!pictureSelected()) return false;
    Apartment apartment;
    if (FAILED(apartment.init) && apartment.init != RPC_E_CHANGED_MODE) return false;
    ComPtr<IDesktopWallpaper> wallpaper;
    if (FAILED(CoCreateInstance(__uuidof(::DesktopWallpaper), nullptr,
                                CLSCTX_LOCAL_SERVER | CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wallpaper))))
        return false;
    DESKTOP_WALLPAPER_POSITION position{};
    DESKTOP_SLIDESHOW_STATE state{};
    UINT monitors{};
    if (FAILED(wallpaper->GetStatus(&state)) || (state & (DSS_SLIDESHOW | DSS_DISABLED_BY_REMOTE_SESSION)) ||
        FAILED(wallpaper->GetPosition(&position)) || position == DWPOS_SPAN || position == DWPOS_TILE ||
        FAILED(wallpaper->GetBackgroundColor(&background_)) ||
        FAILED(wallpaper->GetMonitorDevicePathCount(&monitors)))
        return false;

    ShellString path(nullptr, CoTaskMemFree);
    for (UINT i = 0; i < monitors && !path; ++i) {
        wchar_t* id{};
        if (FAILED(wallpaper->GetMonitorDevicePathAt(i, &id))) continue;
        ShellString device(id, CoTaskMemFree);
        RECT bounds{};
        if (FAILED(wallpaper->GetMonitorRECT(device.get(), &bounds)) || !EqualRect(&bounds, &monitor)) continue;
        wchar_t* filename{};
        if (SUCCEEDED(wallpaper->GetWallpaper(device.get(), &filename))) path.reset(filename);
    }
    return path && decode(path.get(), position, monitor);
}

bool DesktopWallpaper::decode(const wchar_t* path, int position, const RECT& monitor) {
    LocalFile file;
    if (!file.open(path)) return false;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    UINT count{}, originalW{}, originalH{};
    GUID format{};
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) ||
        FAILED(wic->CreateDecoderFromFileHandle(reinterpret_cast<ULONG_PTR>(file.handle), nullptr,
                                                WICDecodeMetadataCacheOnDemand, &decoder)) ||
        FAILED(decoder->GetContainerFormat(&format)) ||
        (format != GUID_ContainerFormatPng && format != GUID_ContainerFormatJpeg &&
         format != GUID_ContainerFormatBmp) ||
        FAILED(decoder->GetFrameCount(&count)) || count != 1 || FAILED(decoder->GetFrame(0, &frame)) ||
        FAILED(frame->GetSize(&originalW, &originalH)) || !originalW || !originalH ||
        static_cast<double>(originalW) * originalH > 100'000'000 || !standardOrientation(frame.Get()))
        return false;

    double mw = monitor.right - monitor.left, mh = monitor.bottom - monitor.top;
    displayWidth_ = originalW;
    displayHeight_ = originalH;
    switch (position) {
    case DWPOS_CENTER:
        break;
    case DWPOS_STRETCH:
        displayWidth_ = mw;
        displayHeight_ = mh;
        break;
    case DWPOS_FIT:
    case DWPOS_FILL: {
        const double sx = mw / originalW, sy = mh / originalH;
        const double scale = position == DWPOS_FILL ? std::max(sx, sy) : std::min(sx, sy);
        displayWidth_ = std::max(1.0, std::round(originalW * scale));
        displayHeight_ = std::max(1.0, std::round(originalH * scale));
        break;
    }
    default:
        return false;
    }
    left_ = monitor.left + std::floor((mw - displayWidth_) / 2);
    top_ = monitor.top + std::floor((mh - displayHeight_) / 2);
    // A 16 MiB cap bounds the retained image independently of monitor and file size.
    const double w = std::min<double>(originalW, displayWidth_),
                 h = std::min<double>(originalH, displayHeight_);
    const double ratio = std::min({1.0, 4096.0 / std::max(w, h), std::sqrt(4'194'304.0 / (w * h))});
    width_ = std::max<UINT>(1, static_cast<UINT>(w * ratio));
    height_ = std::max<UINT>(1, static_cast<UINT>(h * ratio));
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(frame.Get(), width_, height_, WICBitmapInterpolationModeFant)) ||
        FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(scaler.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                                     nullptr, 0.0, WICBitmapPaletteTypeCustom)))
        return false;
    std::vector<DWORD> decoded(static_cast<size_t>(width_) * height_);
    if (FAILED(converter->CopyPixels(nullptr, width_ * 4, static_cast<UINT>(decoded.size() * 4),
                                     reinterpret_cast<BYTE*>(decoded.data()))))
        return false;
    pixels_ = std::move(decoded);
    return true;
}

void DesktopWallpaper::invalidate() {
    dirty_ = true;
    std::vector<DWORD>().swap(pixels_);
    invalidateIcons();
}

void DesktopWallpaper::invalidateIcons() { iconsDirty_ = true; }

bool DesktopWallpaper::update(HWND widget, bool embedded, const RECT& area) {
    const bool previous = usable_;
    usable_ = false;
    if (!embedded) {
        invalidate();
        return previous;
    }
    HMONITOR monitor = MonitorFromRect(&area, MONITOR_DEFAULTTONULL);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    RECT intersection{};
    RECT checked = area;
    InflateRect(&checked, 32, 32); // include samples displaced beyond the window edge.
    HWND icons{};
    if (!monitor || !GetMonitorInfoW(monitor, &info) || !IntersectRect(&intersection, &area, &info.rcMonitor) ||
        !EqualRect(&intersection, &area) || !exposesDesktop(widget, checked, icons))
        return previous;

    const bool reload = dirty_ || !EqualRect(&monitor_, &info.rcMonitor);
    if (reload) {
        dirty_ = false;
        monitor_ = info.rcMonitor;
        pixels_.clear();
        try {
            load(monitor_);
        } catch (const std::bad_alloc&) {
            return previous;
        }
    }
    if (pixels_.empty()) return previous;

    const bool iconChange = iconsDirty_ || icons_ != icons || reload;
    if (iconChange) {
        iconsDirty_ = false;
        icons_ = icons;
        iconsKnown_ = desktopIconRects(icons, iconRects_);
    }
    if (!iconsKnown_) return previous;

    const bool moved = !EqualRect(&bounds_, &area);
    if (moved || iconChange) {
        bounds_ = area;
        checkedArea_ = checked;
        blocked_.clear();
        for (const auto& icon : iconRects_)
            if (IntersectRect(&intersection, &checked, &icon)) blocked_.push_back(intersection);
    }
    usable_ = true;
    return !previous || reload || moved || iconChange;
}

BackdropSampler DesktopWallpaper::sampler() const {
    return usable_ && !dirty_ && !iconsDirty_ ? BackdropSampler{this, sample} : BackdropSampler{};
}

bool DesktopWallpaper::sample(const void* context, float x, float y, COLORREF& result) {
    const auto& image = *static_cast<const DesktopWallpaper*>(context);
    if (!image.usable_ || image.dirty_ || image.iconsDirty_ || x < image.monitor_.left ||
        x >= image.monitor_.right || y < image.monitor_.top || y >= image.monitor_.bottom ||
        x < image.checkedArea_.left || x >= image.checkedArea_.right || y < image.checkedArea_.top ||
        y >= image.checkedArea_.bottom)
        return false;
    for (const auto& r : image.blocked_)
        if (x >= r.left && x < r.right && y >= r.top && y < r.bottom) return false;
    const double nx = (x - image.left_) / image.displayWidth_, ny = (y - image.top_) / image.displayHeight_;
    if (nx < 0 || nx >= 1 || ny < 0 || ny >= 1) {
        result = image.background_;
        return true;
    }
    const double px = std::clamp(nx * image.width_ - 0.5, 0.0, image.width_ - 1.0);
    const double py = std::clamp(ny * image.height_ - 0.5, 0.0, image.height_ - 1.0);
    const UINT ix = static_cast<UINT>(px), iy = static_cast<UINT>(py);
    const UINT jx = std::min(ix + 1, image.width_ - 1), jy = std::min(iy + 1, image.height_ - 1);
    DWORD a = image.pixels_[iy * image.width_ + ix], b = image.pixels_[iy * image.width_ + jx];
    DWORD c = image.pixels_[jy * image.width_ + ix], d = image.pixels_[jy * image.width_ + jx];
    if ((a & b & c & d) >> 24 != 255) return false;
    const double fx = px - ix, fy = py - iy;
    auto channel = [&](unsigned shift) {
        auto value = [shift](DWORD v) { return double((v >> shift) & 255); };
        const double upper = value(a) + (value(b) - value(a)) * fx;
        const double lower = value(c) + (value(d) - value(c)) * fx;
        return static_cast<BYTE>(std::lround(upper + (lower - upper) * fy));
    };
    result = RGB(channel(16), channel(8), channel(0));
    return true;
}
} // namespace glass
