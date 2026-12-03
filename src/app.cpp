#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <imm.h>
#include <objidl.h>
#include <gdiplus.h>
#include <optional>
#include <algorithm>
#include <cwctype>
#include <string>
#include <vector>

#include "desktop_mode.h"
#include "desktop_wallpaper.h"
#include "live_backdrop.h"
#include "input_accessibility.h"
#include "task_store.h"
#include "window_material.h"
#include "glass_controls.h"
#include "task_list_view.h"
#include "widget_surface.h"
#include "layered_presenter.h"

namespace {
constexpr wchar_t kName[] = L"桌面待办";
constexpr wchar_t kClass[] = L"DesktopTodoNativeWindow";
enum ControlId { Input = 101, Add, List, Remove, Close = 107, Undo };
constexpr UINT StartDesktop = WM_APP + 1;
constexpr UINT PresentGlass = WM_APP + 2;
constexpr UINT RefreshBackdrop = WM_APP + 3;
constexpr UINT RefreshRows = WM_APP + 4;
constexpr UINT_PTR CaretTimer = 3, LightTimer = 4, BackdropTimer = 5;

int effectiveDpi(HWND window) {
    using GetDpi = UINT(WINAPI*)(HWND);
    static auto getDpi =
        reinterpret_cast<GetDpi>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
    if (getDpi) {
        const UINT value = getDpi(window);
        if (value) return static_cast<int>(value);
    }
    HDC dc = GetDC(window);
    if (!dc) return 96;
    const int value = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(window, dc);
    return value > 0 ? value : 96;
}

// The cached wallpaper is only a valid lens source while Explorer is directly
// behind the widget. Observe desktop geometry changes without reading screen pixels.
class WallpaperEvents {
public:
    ~WallpaperEvents() { watch(nullptr); }
    bool watch(HWND target) {
        if (target == window_) return target != nullptr && geometry_ && foreground_;
        if (geometry_) UnhookWinEvent(geometry_);
        if (foreground_) UnhookWinEvent(foreground_);
        geometry_ = foreground_ = nullptr;
        window_ = target;
        pending_ = false;
        iconsChanged_ = true;
        current_ = target ? this : nullptr;
        if (!target) return false;
        constexpr DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
        geometry_ = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_NAMECHANGE, nullptr, onChange,
                                    0, 0, flags);
        foreground_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, onChange,
                                      0, 0, flags);
        return geometry_ && foreground_;
    }
    void acknowledge() { pending_ = false; }
    bool takeIconChanges() {
        const bool changed = iconsChanged_;
        iconsChanged_ = false;
        return changed;
    }

private:
    HWND window_{};
    HWINEVENTHOOK geometry_{}, foreground_{};
    bool pending_ = false, iconsChanged_ = false;
    inline static thread_local WallpaperEvents* current_{};
    static void CALLBACK onChange(HWINEVENTHOOK, DWORD event, HWND source, LONG object, LONG child,
                                  DWORD, DWORD) {
        auto* self = current_;
        if (!self || !source) return;
        if (event != EVENT_SYSTEM_FOREGROUND) {
            if (object != OBJID_WINDOW && object != OBJID_CLIENT) return;
            const bool geometry = event == EVENT_OBJECT_CREATE || event == EVENT_OBJECT_DESTROY ||
                                  event == EVENT_OBJECT_SHOW || event == EVENT_OBJECT_HIDE ||
                                  event == EVENT_OBJECT_REORDER || event == EVENT_OBJECT_LOCATIONCHANGE;
            if (!geometry && event != EVENT_OBJECT_STATECHANGE && event != EVENT_OBJECT_NAMECHANGE) return;
            // A wallpaper engine may attach a child to Explorer's desktop host.
            // Regular child controls in applications do not affect the backdrop.
            if (GetWindowLongPtrW(source, GWL_STYLE) & WS_CHILD) {
                wchar_t name[16]{};
                GetClassNameW(GetAncestor(source, GA_ROOT), name, 16);
                if (wcscmp(name, L"WorkerW") && wcscmp(name, L"Progman")) return;
                GetClassNameW(source, name, 16);
                if (!wcscmp(name, L"SysListView32")) self->iconsChanged_ = true;
                else if (!geometry || child != CHILDID_SELF) return;
            } else if (!geometry || child != CHILDID_SELF) return;
        }
        if (!self->pending_) self->pending_ = PostMessageW(self->window_, RefreshBackdrop, 0, 0) != FALSE;
    }
};

struct Widget {
    InputAccessibleName inputName;
    HWND hwnd{}, originalOwner{}, input{}, add{}, list{}, remove{}, undo{}, close{};
    HFONT font{};
    window_material::Mode material = window_material::Mode::Opaque;
    LayeredPresenter presenter;
    glass::DesktopWallpaper wallpaper;
    glass::LiveBackdrop live;
    bool pollingBackdrop = false;
    WallpaperEvents wallpaperEvents;
    bool framePending = false, caretOn = false, lightPending = false;
    float lightX = .24f, lightY = .12f;
    int dpi = 96, currentMode = 0, clipWidth = -1, clipHeight = -1;
    bool populating = false, motion = false, updatingTheme = false, clipped = false, ready = false;
    bool completedExpanded = false;
    std::optional<long long> pendingCheck;
    std::filesystem::path dataDirectory;
    TaskStore store;
    std::vector<Task> tasks;
    std::optional<Task> deleted;
    glass::TaskListView rows;
    WidgetSurface surface;

    int px(int dip) const { return MulDiv(dip, dpi, 96); }

    void showError(const std::wstring& message) {
        MessageBoxW(hwnd, message.c_str(), kName, MB_ICONWARNING | MB_OK);
    }

    HWND child(const wchar_t* cls, const wchar_t* title, DWORD style, int id) {
        return CreateWindowExW(0, cls, title, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, hwnd,
                               reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr),
                               nullptr);
    }

    HWND button(int id, const wchar_t* name, glass::ButtonKind kind) {
        HWND control = child(L"BUTTON", name, WS_TABSTOP | BS_OWNERDRAW, id);
        if (control && glass::attachButton(control, kind)) return control;
        return nullptr;
    }

    void invalidate() {
        surface.invalidate();
        InvalidateRect(hwnd, nullptr, FALSE);
        requestFrame();
    }

    void updateFont() {
        HFONT old = font;
        font =
            CreateFontW(-px(16), 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        for (HWND c : {input, add, list, remove, undo, close})
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        rows.configure(surface.colors, dpi, font, motion);
        if (old) DeleteObject(old);
    }

    bool usesLayeredWindow() const { return material == window_material::Mode::Layered; }

    void requestFrame() {
        if (ready && usesLayeredWindow() && !framePending && !IsIconic(hwnd))
            framePending = PostMessageW(hwnd, PresentGlass, 0, 0) != FALSE;
    }

    void refreshBackdrop(bool geometryChanged = true) {
        if (!ready) return;
        const bool visible = usesLayeredWindow() && IsWindowVisible(hwnd) && !IsIconic(hwnd);
        RECT client{};
        GetClientRect(hwnd, &client);
        MapWindowPoints(hwnd, HWND_DESKTOP, reinterpret_cast<POINT*>(&client), 2);
        bool changed = false;
        if (geometryChanged || !visible) {
            const bool watch = wallpaperEvents.watch(visible && currentMode == 1 ? hwnd : nullptr);
            if (wallpaperEvents.takeIconChanges()) wallpaper.invalidateIcons();
            changed = wallpaper.update(hwnd, watch, client);
        }
        if (visible) {
            if (!pollingBackdrop) pollingBackdrop = SetTimer(hwnd, BackdropTimer, 50, nullptr) != 0;
            changed = live.update(hwnd, client, dpi) || changed;
        } else {
            if (pollingBackdrop) KillTimer(hwnd, BackdropTimer);
            pollingBackdrop = false;
            changed = live.clear() || changed;
        }
        if (surface.setBackdrop(live.sampler(wallpaper.sampler()), {client.left, client.top}) || changed)
            invalidate();
    }

    void resetCaret() {
        KillTimer(hwnd, CaretTimer);
        caretOn = usesLayeredWindow() && GetFocus() == input && !IsIconic(hwnd);
        UINT delay = GetCaretBlinkTime();
        if (caretOn && delay && delay != INFINITE) SetTimer(hwnd, CaretTimer, delay, nullptr);
        requestFrame();
    }

    void present() {
        framePending = false;
        if (!ready || !usesLayeredWindow() || IsIconic(hwnd)) return;
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        if (IsRectEmpty(&bounds)) return;
        if (!presenter.present(hwnd, surface, input, list, caretOn)) preferences(true);
    }

    void trackLight(HWND source, LPARAM coordinates) {
        if (!ready || !motion || !surface.colors.backdrop) return;
        POINT point{GET_X_LPARAM(coordinates), GET_Y_LPARAM(coordinates)};
        MapWindowPoints(source, hwnd, &point, 1);
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        if (IsRectEmpty(&bounds)) return;
        // Limit material redraws to changes the eye can distinguish on a small widget.
        float x = std::clamp(MulDiv(point.x, 12, bounds.right), 0, 12) / 12.f;
        float y = std::clamp(MulDiv(point.y, 12, bounds.bottom), 0, 12) / 12.f;
        if (x == lightX && y == lightY) return;
        lightX = x;
        lightY = y;
        if (!lightPending) lightPending = SetTimer(hwnd, LightTimer, 32, nullptr) != 0;
    }

    bool isMenuBackground(POINT screen) const {
        POINT client = screen;
        ScreenToClient(hwnd, &client);
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        if (!PtInRect(&bounds, client)) return false;
        HWND target = ChildWindowFromPointEx(hwnd, client, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED);
        if (target != list) return target == hwnd;
        client = screen;
        ScreenToClient(list, &client);
        GetClientRect(list, &bounds);
        if (!PtInRect(&bounds, client)) return false; // The scrollbar handles its own right click.
        LVHITTESTINFO hit{};
        hit.pt = client;
        return ListView_HitTest(list, &hit) < 0;
    }

    void contextMenu(POINT screen) {
        if (screen.x != -1 || screen.y != -1) {
            if (!isMenuBackground(screen)) return;
        }
        const int choice = glass::chooseMode(hwnd, currentMode, screen);
        if (choice >= 0) setMode(choice);
    }

    static LRESULT CALLBACK relayChild(HWND child, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id,
                                       DWORD_PTR data) {
        auto* w = reinterpret_cast<Widget*>(data);
        if (msg == WM_NCDESTROY) {
            RemoveWindowSubclass(child, relayChild, id);
            return DefSubclassProc(child, msg, wp, lp);
        }
        if (msg == WM_MOUSEMOVE) w->trackLight(child, lp);
        if (child == w->list && (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP)) {
            POINT screen{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(child, &screen);
            if (w->isMenuBackground(screen)) {
                if (msg == WM_RBUTTONUP) w->contextMenu(screen);
                return 0;
            }
        }
        if (w->ready && w->usesLayeredWindow()) {
            // The HWND still owns interaction and accessibility. Its visible pixels
            // are rendered once by the presenter in response to WM_PRINTCLIENT.
            if (msg == WM_PAINT && !wp) {
                PAINTSTRUCT ps{};
                BeginPaint(child, &ps);
                EndPaint(child, &ps);
                w->requestFrame();
                return 0;
            }
            if (msg == WM_NCPAINT || msg == WM_ERASEBKGND) {
                if (msg == WM_NCPAINT) w->requestFrame();
                return msg == WM_ERASEBKGND;
            }
        }
        LRESULT result = DefSubclassProc(child, msg, wp, lp);
        if (!w->ready || !w->usesLayeredWindow()) return result;
        switch (msg) {
        case WM_KEYDOWN:
        case WM_CHAR:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_SETTEXT:
        case EM_SETSEL:
        case WM_IME_COMPOSITION:
        case WM_IME_ENDCOMPOSITION:
            if (child == w->input && GetFocus() == child)
                w->resetCaret();
            else
                w->requestFrame();
            break;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_NCLBUTTONDOWN:
        case WM_MOUSEWHEEL:
        case WM_VSCROLL:
        case WM_HSCROLL:
        case WM_MOUSELEAVE:
        case BM_SETSTATE:
            w->requestFrame();
            break;
        case LVM_ENSUREVISIBLE:
        case LVM_SCROLL:
            // The common control can move pixels without issuing WM_PAINT.
            if (child == w->list) w->requestFrame();
            break;
        }
        return result;
    }

    void preferences(bool forceOpaque = false, bool refreshPalette = false) {
        if (updatingTheme) return;
        updatingTheme = true;
        HIGHCONTRASTW contrast{sizeof(contrast)};
        SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0);
        const bool high = (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
        BOOL animate = FALSE;
        SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0);
        const bool nextMotion = animate && !high;
        auto previous = material;
        material = window_material::apply(hwnd, high, forceOpaque);
        const auto palette = glass::theme(window_material::prefersDark(), high, usesLayeredWindow());
        const bool changed = material != previous || surface.colors.dark != palette.dark ||
                             surface.colors.highContrast != high || motion != nextMotion;
        if (changed || !ready || refreshPalette) {
            motion = nextMotion;
            if (clipped) {
                clipped = false;
                SetWindowRgn(hwnd, nullptr, FALSE);
            }
            surface.colors = palette;
            if (!usesLayeredWindow()) presenter.release();
            if (!motion) {
                KillTimer(hwnd, LightTimer);
                lightPending = false;
                lightX = .24f;
                lightY = .12f;
                surface.setLight(lightX, lightY);
            }
            clipWidth = -1;
            if (ready) {
                resetCaret();
                rows.configure(surface.colors, dpi, font, motion);
                refreshBackdrop();
                layout();
            }
        }
        updatingTheme = false;
    }

    bool create() {
        dpi = effectiveDpi(hwnd);
        originalOwner = GetWindow(hwnd, GW_OWNER);
        close = button(Close, L"关闭", glass::ButtonKind::Close);
        undo = button(Undo, L"撤销删除", glass::ButtonKind::Undo);
        remove = button(Remove, L"删除选中任务", glass::ButtonKind::Remove);
        list = child(WC_LISTVIEWW, L"任务列表",
                     WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER, List);
        input = child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, Input);
        add = button(Add, L"添加待办", glass::ButtonKind::Add);
        if (!close || !undo || !remove || !list || !input || !add) return false;
        if (!inputName.attach(input)) return false;
        preferences();
        SendMessageW(input, EM_SETLIMITTEXT, 500, 0);
        SendMessageW(input, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
        if (!glass::attachEntryHint(input, surface, L"添加一项待办…")) return false;
        ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        LVCOLUMNW column{};
        column.mask = LVCF_WIDTH;
        column.cx = px(320);
        ListView_InsertColumn(list, 0, &column);
        if (!rows.attach(list, tasks, surface)) return false;
        for (HWND child : {close, list, input, add, remove, undo})
            if (!SetWindowSubclass(child, relayChild, 1, reinterpret_cast<DWORD_PTR>(this))) return false;
        updateFont();
        ShowWindow(undo, SW_HIDE);
        ShowWindow(remove, SW_HIDE);
        if (!store.open(dataDirectory) || !store.readCompletedExpanded(completedExpanded) || !reload()) {
            showError(L"无法打开待办数据。\n" + store.error());
            return false;
        }
        ready = true;
        layout();
        return true;
    }

    void fitTaskColumn() {
        RECT client{};
        GetClientRect(list, &client);
        const int width = std::max(1L, client.right - 1);
        if (ListView_GetColumnWidth(list, 0) != width) ListView_SetColumnWidth(list, 0, width);
    }

    void layout() {
        if (!ready) return;
        RECT r{};
        GetClientRect(hwnd, &r);
        const int width = r.right, height = r.bottom;
        if (width <= 0 || height <= 0) return;
        const bool compactLayout = height < px(390);
        rows.setCompact(compactLayout);
        surface.dpi = dpi;
        const int margin = px(compactLayout ? 10 : 14);
        auto move = [](HWND c, int x, int y, int w, int h) {
            MoveWindow(c, x, y, std::max(0, w), std::max(0, h), FALSE);
        };
        const int toolY = px(7), toolH = px(32);
        move(close, width - margin - toolH, toolY, toolH, toolH);
        int actionX = width - margin - toolH - px(5);
        if (selectedTask() >= 0) {
            actionX -= toolH;
            move(remove, actionX, toolY, toolH, toolH);
            actionX -= px(5);
        }
        if (deleted) move(undo, actionX - px(58), toolY, px(58), toolH);
        const int cardY = toolY + toolH + px(4), footerH = px(compactLayout ? 46 : 52);
        RECT composer{margin, height - margin - footerH, width - margin, height - margin};
        RECT card{margin, cardY, width - margin, composer.top - px(10)};
        auto& l = surface.layout;
        l.listCard = card;
        l.composer = composer;
        const int inset = px(9);
        move(list, card.left + inset, card.top + inset, card.right - card.left - 2 * inset,
             card.bottom - card.top - 2 * inset);
        fitTaskColumn();

        const int actionSize = px(compactLayout ? 32 : 36);
        const int centerY = (composer.top + composer.bottom) / 2;
        move(add, composer.right - px(9) - actionSize, centerY - actionSize / 2, actionSize, actionSize);
        const int editHeight = px(24);
        l.inputBox = {composer.left + px(18), centerY - editHeight / 2 + px(1),
                      composer.right - px(20) - actionSize, centerY - editHeight / 2 + px(1) + editHeight};
        move(input, l.inputBox.left, l.inputBox.top, l.inputBox.right - l.inputBox.left, editHeight);

        if (!surface.colors.backdrop && !surface.colors.highContrast &&
            (width != clipWidth || height != clipHeight)) {
            clipWidth = width;
            clipHeight = height;
            HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, px(40), px(40));
            if (region && SetWindowRgn(hwnd, region, FALSE))
                clipped = true;
            else if (region)
                DeleteObject(region);
        }
        invalidate();
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    }

    int selectedTask() const { return rows.taskIndex(ListView_GetNextItem(list, -1, LVNI_SELECTED)); }

    void updateActions() {
        const bool selected = selectedTask() >= 0;
        EnableWindow(remove, selected);
        bool changed = ((GetWindowLongW(remove, GWL_STYLE) & WS_VISIBLE) != 0) != selected ||
                       ((GetWindowLongW(undo, GWL_STYLE) & WS_VISIBLE) != 0) != deleted.has_value();
        ShowWindow(remove, selected ? SW_SHOWNA : SW_HIDE);
        ShowWindow(undo, deleted ? SW_SHOWNA : SW_HIDE);
        if (changed && ready) layout();
    }

    void populateRows() {
        const int previousTop = ListView_GetTopIndex(list);
        populating = true;
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(list);
        rows.project(completedExpanded);
        for (int row = 0; row < rows.rowCount(); ++row) {
            const int index = rows.taskIndex(row);
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = row;
            item.pszText =
                index >= 0 ? tasks[index].title.data()
                           : const_cast<wchar_t*>(completedExpanded ? L"已完成，已展开" : L"已完成，已折叠");
            ListView_InsertItem(list, &item);
            const UINT state = index < 0 ? 0 : INDEXTOSTATEIMAGEMASK(tasks[index].done ? 2 : 1);
            ListView_SetItemState(list, row, state, LVIS_STATEIMAGEMASK);
        }
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        fitTaskColumn();
        RECT itemRect{};
        if (previousTop > 0 && ListView_GetItemRect(list, 0, &itemRect, LVIR_BOUNDS))
            ListView_Scroll(list, 0, previousTop * (itemRect.bottom - itemRect.top));
        populating = false;
        rows.refreshed();
        updateActions();
        requestFrame();
    }

    bool reload() {
        if (!store.list(tasks)) return false;
        pendingCheck.reset();
        populateRows();
        return true;
    }

    void selectRow(int row) {
        if (row < 0 || row >= rows.rowCount()) return;
        ListView_SetItemState(list, row, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
        ListView_EnsureVisible(list, row, FALSE);
    }

    void toggleCompleted() {
        if (rows.headingRow() < 0) return;
        if (!store.saveCompletedExpanded(!completedExpanded)) {
            showError(store.error());
            return;
        }
        completedExpanded = !completedExpanded;
        populateRows();
        selectRow(rows.headingRow());
    }

    void addTask() {
        const int n = GetWindowTextLengthW(input);
        if (!n) return;
        std::wstring text(n + 1, L'\0');
        text.resize(GetWindowTextW(input, text.data(), n + 1));
        auto start = std::find_if_not(text.begin(), text.end(), [](wchar_t c) { return std::iswspace(c); });
        auto end =
            std::find_if_not(text.rbegin(), text.rend(), [](wchar_t c) { return std::iswspace(c); }).base();
        if (start >= end) {
            SetFocus(input);
            return;
        }
        if (!store.add(std::wstring(start, end))) {
            showError(store.error());
            return;
        }
        SetWindowTextW(input, L"");
        if (!reload()) {
            showError(store.error());
            return;
        }
        const int row = rows.rowForTask(static_cast<int>(tasks.size()) - 1);
        if (row >= 0) ListView_EnsureVisible(list, row, FALSE);
        SetFocus(input);
    }

    void eraseSelected() {
        const int row = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        const int i = rows.taskIndex(row);
        if (i < 0) return;
        if (!store.remove(tasks[i].id)) {
            showError(store.error());
            return;
        }
        deleted = tasks[i];
        if (!reload()) {
            showError(store.error());
            return;
        }
        selectRow(std::min(row, rows.rowCount() - 1));
        SetFocus(tasks.empty() ? input : list);
    }

    void undoDelete() {
        if (!deleted) return;
        if (!store.restore(*deleted)) {
            showError(store.error());
            return;
        }
        const long long id = deleted->id;
        deleted.reset();
        if (!reload()) {
            showError(store.error());
            return;
        }
        auto it = std::find_if(tasks.begin(), tasks.end(), [id](const Task& t) { return t.id == id; });
        const int row = rows.rowForTask(static_cast<int>(it - tasks.begin()));
        selectRow(row >= 0 ? row : rows.headingRow());
        SetFocus(list);
    }

    void onItemChange(const NMLISTVIEW& v) {
        if (populating || !(v.uChanged & LVIF_STATE)) return;
        if ((v.uNewState ^ v.uOldState) & LVIS_SELECTED) updateActions();
        const int index = rows.taskIndex(v.iItem);
        if (index < 0 || !((v.uNewState ^ v.uOldState) & LVIS_STATEIMAGEMASK)) return;
        Task& task = tasks[index];
        const bool checked = (v.uNewState & LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2);
        if (checked == task.done) return;
        if (store.setDone(task.id, checked)) {
            task.done = checked;
            // The list is still dispatching the state change. Reorder after the
            // native control finishes operating on this row.
            if (!pendingCheck) PostMessageW(hwnd, RefreshRows, 0, 0);
            pendingCheck = task.id;
        } else {
            populating = true;
            ListView_SetCheckState(list, v.iItem, task.done);
            populating = false;
            showError(store.error());
        }
    }

    void finishCheck() {
        if (!pendingCheck) return;
        const auto changed = std::find_if(tasks.begin(), tasks.end(),
                                          [&](const Task& task) { return task.id == *pendingCheck; });
        pendingCheck.reset();
        const int selected = selectedTask();
        const int oldRow = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        populateRows();
        const int target = rows.rowForTask(selected);
        if (oldRow >= 0) selectRow(target >= 0 ? target : std::min(oldRow, rows.rowCount() - 1));
        if (changed != tasks.end())
            rows.completionChanged(rows.rowForTask(static_cast<int>(changed - tasks.begin())), changed->done);
    }

    void setMode(int id, bool startup = false) {
        std::wstring error;
        if (ApplyWindowMode(hwnd, originalOwner, id, error)) {
            currentMode = id;
            refreshBackdrop();
        } else if (!startup) {
            EDITBALLOONTIP tip{sizeof(tip), L"窗口模式", error.c_str(), TTI_WARNING};
            SendMessageW(input, EM_SHOWBALLOONTIP, 0, reinterpret_cast<LPARAM>(&tip));
        }
    }

    LRESULT hitTest(POINT point) const {
        ScreenToClient(hwnd, &point);
        RECT r{};
        GetClientRect(hwnd, &r);
        int edge = px(6);
        bool l = point.x < edge, t = point.y < edge, b = point.y >= r.bottom - edge,
             right = point.x >= r.right - edge;
        if (l) return t ? HTTOPLEFT : (b ? HTBOTTOMLEFT : HTLEFT);
        if (right) return t ? HTTOPRIGHT : (b ? HTBOTTOMRIGHT : HTRIGHT);
        if (t) return HTTOP;
        if (b) return HTBOTTOM;
        HWND child = ChildWindowFromPointEx(hwnd, point, CWP_SKIPINVISIBLE | CWP_SKIPDISABLED);
        if (point.y < surface.layout.listCard.top && child == hwnd) return HTCAPTION;
        return HTCLIENT;
    }

    ~Widget() {
        if (font) DeleteObject(font);
    }
};

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* w = static_cast<Widget*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        w->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(w));
    }
    auto* w = reinterpret_cast<Widget*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!w) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_CREATE:
        return w->create() ? 0 : -1;
    case WM_NCCALCSIZE:
        return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) w->layout();
        if (w->ready) {
            w->refreshBackdrop();
            w->resetCaret();
        }
        return 0;
    case WM_MOVE:
        if (w->ready) w->refreshBackdrop();
        break;
    case WM_DPICHANGED: {
        w->dpi = HIWORD(wp);
        if (w->ready) w->updateFont();
        auto* r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        w->layout();
        w->refreshBackdrop();
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lp);
        info->ptMinTrackSize = {w->px(350), w->px(282)};
        return 0;
    }
    case WM_NCHITTEST:
        if (w->ready) return w->hitTest({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        break;
    case WM_NCRBUTTONDOWN:
        if (wp == HTCAPTION) return 0; // Keep the release out of the system caption-menu tracking loop.
        break;
    case WM_NCRBUTTONUP:
        if (wp == HTCAPTION) {
            w->contextMenu({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
            return 0;
        }
        break;
    case WM_CONTEXTMENU:
        if (w->ready && reinterpret_cast<HWND>(wp) != w->input)
            w->contextMenu({GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT r{};
        GetClientRect(hwnd, &r);
        if (w->usesLayeredWindow())
            w->requestFrame();
        else
            w->surface.blit(dc, r.right, r.bottom, ps.rcPaint, {ps.rcPaint.left, ps.rcPaint.top});
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: {
        RECT r{};
        GetClientRect(hwnd, &r);
        w->surface.blit(reinterpret_cast<HDC>(wp), r.right, r.bottom, r, {0, 0});
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT:
        if (reinterpret_cast<HWND>(lp) == w->input)
            return reinterpret_cast<LRESULT>(
                glass::entryColors(w->input, reinterpret_cast<HDC>(wp), w->surface));
        break;
    case WM_DRAWITEM: {
        auto* d = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if (!d || !w->ready) break;
        if (glass::drawButton(*d, w->surface, w->motion)) return TRUE;
        break;
    }
    case WM_NOTIFY: {
        auto* h = reinterpret_cast<NMHDR*>(lp);
        LRESULT result{};
        if (!h || !w->list) break;
        if (w->ready && w->rows.onNotify(h, result)) return result;
        if (h->hwndFrom == w->list && h->code == LVN_ITEMCHANGED)
            w->onItemChange(*reinterpret_cast<NMLISTVIEW*>(lp));
        break;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == Input && (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS)) {
            w->surface.inputFocused = HIWORD(wp) == EN_SETFOCUS;
            w->resetCaret();
            w->invalidate();
            return 0;
        }
        if (HIWORD(wp) != BN_CLICKED) break;
        switch (LOWORD(wp)) {
        case Add:
            w->addTask();
            return 0;
        case Remove:
            w->eraseSelected();
            return 0;
        case Undo:
            w->undoDelete();
            return 0;
        case Close:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        break;
    case WM_MOUSEMOVE:
        w->trackLight(hwnd, lp);
        break;
    case WM_SHOWWINDOW:
        if (w->ready) PostMessageW(hwnd, RefreshBackdrop, 0, 0);
        if (wp) w->requestFrame();
        break;
    case glass::TaskListView::ToggleCompleted:
        w->toggleCompleted();
        return 0;
    case RefreshRows:
        w->finishCheck();
        return 0;
    case PresentGlass:
        w->present();
        return 0;
    case RefreshBackdrop:
        w->wallpaperEvents.acknowledge();
        w->refreshBackdrop();
        return 0;
    case WM_POWERBROADCAST:
        if (w->ready && (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND)) {
            w->wallpaper.invalidate();
            w->refreshBackdrop();
            w->requestFrame();
        }
        break;
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
        if (w->ready) {
            w->wallpaper.invalidate();
            w->preferences(false, true);
        }
        break;
    case WM_TIMER:
        if (wp == BackdropTimer) w->refreshBackdrop(false);
        if (wp == CaretTimer) {
            if (!w->usesLayeredWindow() || GetFocus() != w->input || IsIconic(hwnd))
                w->resetCaret();
            else {
                w->caretOn = !w->caretOn;
                w->requestFrame();
            }
        }
        if (wp == LightTimer) {
            KillTimer(hwnd, LightTimer);
            w->lightPending = false;
            if (w->motion && w->surface.colors.backdrop && w->surface.setLight(w->lightX, w->lightY)) {
                RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
                w->requestFrame();
            }
        }
        return 0;
    case StartDesktop:
        w->setMode(1, true);
        if (GetForegroundWindow() == hwnd) SetFocus(w->input);
        return 0;
    case WM_SETFOCUS:
        if (w->ready) SetFocus(w->input);
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        w->ready = false;
        w->wallpaperEvents.watch(nullptr);
        KillTimer(hwnd, BackdropTimer);
        w->inputName.clear();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

struct GraphicsSession {
    ULONG_PTR token{};
    GraphicsSession() {
        Gdiplus::GdiplusStartupInput config;
        Gdiplus::GdiplusStartup(&token, &config, nullptr);
    }
    ~GraphicsSession() {
        if (token) Gdiplus::GdiplusShutdown(token);
    }
};

bool composing(HWND edit) {
    HIMC context = ImmGetContext(edit);
    if (!context) return false;
    bool active = ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0) > 0;
    ImmReleaseContext(edit, context);
    return active;
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int) {
    GraphicsSession graphics;
    if (!graphics.token) return 1;
    Widget w;
    constexpr wchar_t dataEnv[] = L"DESKTOP_TODO_TEST_DATA_DIR";
    const DWORD chars = GetEnvironmentVariableW(dataEnv, nullptr, 0);
    if (chars > 1) {
        std::wstring value(chars, L'\0');
        const DWORD copied = GetEnvironmentVariableW(dataEnv, value.data(), chars);
        if (copied == 0 || copied >= chars) return 1;
        value.resize(copied);
        w.dataDirectory = value;
    }
    HANDLE unique =
        w.dataDirectory.empty() ? CreateMutexW(nullptr, FALSE, L"Local\\DesktopTodoWidget.Native.1") : nullptr;
    if (unique && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (auto other = FindWindowW(kClass, nullptr)) {
            if (IsIconic(other)) ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        CloseHandle(unique);
        return 0;
    }
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    if (!InitCommonControlsEx(&controls)) return 1;
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = instance;
    wc.lpfnWndProc = WindowProc;
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    if (!RegisterClassExW(&wc)) return 1;
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    const int dpi = effectiveDpi(GetDesktopWindow());
    const int height = std::min<int>(area.bottom - area.top, MulDiv(504, dpi, 96));
    const int width = std::min<int>(area.right - area.left, MulDiv(448, dpi, 96));
    const int x = std::max<int>(area.left, area.right - width - MulDiv(28, dpi, 96));
    const int y = std::max<int>(area.top, area.top + MulDiv(40, dpi, 96));
    if (!CreateWindowExW(WS_EX_TOOLWINDOW, kClass, kName, WS_POPUP | WS_THICKFRAME | WS_CLIPCHILDREN, x, y,
                         width, height, nullptr, nullptr, instance, &w))
        return 1;
    if (w.usesLayeredWindow()) w.present();
    ShowWindow(w.hwnd, SW_SHOWNORMAL);
    UpdateWindow(w.hwnd);
    PostMessageW(w.hwnd, StartDesktop, 0, 0);
    MSG m{};
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (m.message == WM_KEYDOWN && m.wParam == VK_RETURN) {
            if (m.hwnd == w.input && !composing(w.input)) {
                w.addTask();
                continue;
            }
            if (m.hwnd == w.close || m.hwnd == w.undo || m.hwnd == w.remove || m.hwnd == w.add) {
                SendMessageW(m.hwnd, BM_CLICK, 0, 0);
                continue;
            }
        }
        if (m.message == WM_KEYDOWN && m.wParam == 'Z' && (GetKeyState(VK_CONTROL) & 0x8000) && w.deleted &&
            (m.hwnd != w.input || GetWindowTextLengthW(w.input) == 0)) {
            w.undoDelete();
            continue;
        }
        if (m.message == WM_KEYDOWN && m.hwnd == w.list && m.wParam == VK_DELETE) {
            w.eraseSelected();
            continue;
        }
        if (m.message == WM_KEYDOWN && m.wParam == VK_TAB && IsDialogMessageW(w.hwnd, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (unique) CloseHandle(unique);
    return static_cast<int>(m.wParam);
}
