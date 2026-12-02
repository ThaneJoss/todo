#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <algorithm>
#include <cwctype>
#include <string>
#include <vector>

#include "desktop_mode.h"
#include "task_store.h"

namespace {
constexpr wchar_t kName[] = L"桌面待办";
constexpr wchar_t kClass[] = L"DesktopTodoNativeWindow";
enum ControlId { Input = 101, Add, List, Remove, Mode, Status, Close };
constexpr UINT StartDesktop = WM_APP + 1;
constexpr COLORREF Paper = RGB(248, 250, 247);
constexpr COLORREF Ink = RGB(30, 55, 45);
constexpr COLORREF Muted = RGB(62, 90, 77);
constexpr COLORREF Accent = RGB(39, 100, 73);

int effectiveDpi(HWND window) {
    using GetDpi = UINT (WINAPI*)(HWND);
    static auto getDpi = reinterpret_cast<GetDpi>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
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

struct Widget {
    HWND hwnd{}, originalOwner{}, input{}, add{}, list{}, remove{}, mode{}, status{}, close{};
    HFONT font{}, heading{};
    HBRUSH paper{};
    int dpi = 96;
    int currentMode = 0;
    bool populating = false;
    std::filesystem::path dataDirectory;
    TaskStore store;
    std::vector<Task> tasks;

    int px(int value) const { return MulDiv(value, dpi, 96); }

    void showError(const std::wstring& message) {
        MessageBoxW(hwnd, message.c_str(), kName, MB_ICONWARNING | MB_OK);
    }

    HWND child(const wchar_t* cls, const wchar_t* label, DWORD style, int id, DWORD ex = 0) {
        return CreateWindowExW(ex, cls, label, WS_CHILD | WS_VISIBLE | style,
            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
            GetModuleHandleW(nullptr), nullptr);
    }

    void setFonts() {
        HFONT oldFont = font, oldHeading = heading;
        const auto make = [&](int size, int weight) {
            return CreateFontW(-px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                L"Microsoft YaHei UI");
        };
        font = make(15, FW_NORMAL);
        heading = make(22, FW_SEMIBOLD);
        for (HWND c : {input, add, list, remove, mode, status, close})
            SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (oldFont) DeleteObject(oldFont);
        if (oldHeading) DeleteObject(oldHeading);
    }

    bool create() {
        dpi = effectiveDpi(hwnd);
        originalOwner = GetWindow(hwnd, GW_OWNER);
        paper = CreateSolidBrush(Paper);
        input = child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, Input, WS_EX_CLIENTEDGE);
        add = child(L"BUTTON", L"添加", WS_TABSTOP | BS_OWNERDRAW, Add);
        list = child(WC_LISTVIEWW, L"待办任务", WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL |
                     LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER, List, WS_EX_CLIENTEDGE);
        remove = child(L"BUTTON", L"删除所选", WS_TABSTOP | BS_PUSHBUTTON, Remove);
        mode = child(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, Mode);
        status = child(L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS, Status);
        close = child(L"BUTTON", L"关闭", WS_TABSTOP | BS_PUSHBUTTON, Close);
        if (!paper || !input || !add || !list || !remove || !mode || !status || !close) return false;
        SendMessageW(input, EM_SETLIMITTEXT, 500, 0);
        SendMessageW(input, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"输入待办，按回车添加"));
        for (const auto* label : {L"普通窗口", L"嵌入桌面", L"置顶"})
            SendMessageW(mode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        SendMessageW(mode, CB_SETCURSEL, 0, 0);
        ListView_SetExtendedListViewStyle(list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        LVCOLUMNW column{};
        column.mask = LVCF_WIDTH;
        column.cx = px(300);
        ListView_InsertColumn(list, 0, &column);
        setFonts();
        if (!store.open(dataDirectory) || !reload()) {
            showError(L"无法打开待办数据。\n" + store.error());
            return false;
        }
        return true;
    }

    void layout() {
        RECT rect{};
        GetClientRect(hwnd, &rect);
        const int w = rect.right, h = rect.bottom, gap = px(8), margin = px(14);
        const int btn = px(58), selector = px(100);
        const int bar = px(30), editY = h - margin - 2 * bar - gap;
        MoveWindow(close, w-margin-btn, margin, btn, bar, TRUE);
        MoveWindow(mode, w-margin-btn-gap-selector, margin, selector, px(135), TRUE);
        const int listY = margin + bar + px(13);
        MoveWindow(list, margin, listY, w-2*margin, std::max(0,editY-listY-gap), TRUE);
        RECT listRect{};
        GetClientRect(list, &listRect);
        ListView_SetColumnWidth(list, 0, std::max(1L,listRect.right-2));
        MoveWindow(input, margin, editY, w-2*margin-btn-gap, bar, TRUE);
        MoveWindow(add, w-margin-btn, editY, btn, bar, TRUE);
        MoveWindow(status, margin, h-margin-bar, w-2*margin-px(112), bar, TRUE);
        MoveWindow(remove, w-margin-px(86), h-margin-bar, px(86), bar, TRUE);
        InvalidateRect(hwnd, nullptr, TRUE);
    }

    void countText() {
        int complete = static_cast<int>(std::count_if(tasks.begin(), tasks.end(),
            [](const Task& t) { return t.done; }));
        const auto text = std::to_wstring(tasks.size()-complete) + L" 项待办   ·   "
                        + std::to_wstring(complete) + L" 项已完成";
        SetWindowTextW(status, text.c_str());
    }

    bool reload() {
        std::vector<Task> next;
        if (!store.list(next)) return false;
        populating = true;
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        ListView_DeleteAllItems(list);
        tasks.swap(next);
        for (int i = 0; i < static_cast<int>(tasks.size()); ++i) {
            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = i;
            item.pszText = const_cast<wchar_t*>(tasks[i].title.c_str());
            ListView_InsertItem(list, &item);
            ListView_SetCheckState(list, i, tasks[i].done);
        }
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
        InvalidateRect(list, nullptr, TRUE);
        populating = false;
        EnableWindow(remove, FALSE);
        countText();
        return true;
    }

    void addTask() {
        const int n = GetWindowTextLengthW(input);
        if (!n) return;
        std::wstring text(n+1, L'\0');
        text.resize(GetWindowTextW(input, text.data(), n+1));
        auto start = std::find_if_not(text.begin(), text.end(), [](wchar_t c) { return std::iswspace(c); });
        auto end = std::find_if_not(text.rbegin(), text.rend(), [](wchar_t c) { return std::iswspace(c); }).base();
        if (start >= end) return;
        if (!store.add(std::wstring(start, end))) { showError(store.error()); return; }
        SetWindowTextW(input, L"");
        if (!reload()) { showError(store.error()); return; }
        if (!tasks.empty()) ListView_EnsureVisible(list, static_cast<int>(tasks.size())-1, FALSE);
        SetFocus(input);
    }

    void eraseSelected() {
        int i = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        if (i < 0 || i >= static_cast<int>(tasks.size())) return;
        if (!store.remove(tasks[i].id) || !reload()) showError(store.error());
        SetFocus(list);
    }

    void onItemChange(const NMLISTVIEW& v) {
        if (populating || !(v.uChanged & LVIF_STATE)) return;
        EnableWindow(remove, ListView_GetSelectedCount(list) != 0);
        if (v.iItem < 0 || v.iItem >= static_cast<int>(tasks.size()) ||
            !((v.uNewState ^ v.uOldState) & LVIS_STATEIMAGEMASK)) return;
        Task& task = tasks[v.iItem];
        bool checked = (v.uNewState & LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2);
        if (checked == task.done) return;
        if (store.setDone(task.id, checked)) {
            task.done = checked;
            countText();
        } else {
            populating = true;
            ListView_SetCheckState(list, v.iItem, task.done);
            populating = false;
            showError(store.error());
        }
    }

    void setMode(int id) {
        std::wstring error;
        if (ApplyWindowMode(hwnd, originalOwner, id, error)) {
            currentMode = id;
            countText();
        } else {
            SetWindowTextW(status, error.c_str());
        }
        SendMessageW(mode, CB_SETCURSEL, currentMode, 0);
    }

    ~Widget() {
        if (font) DeleteObject(font);
        if (heading) DeleteObject(heading);
        if (paper) DeleteObject(paper);
    }
};

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* w = static_cast<Widget*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        w->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(w));
    }
    auto* w = reinterpret_cast<Widget*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if (!w) return DefWindowProcW(hwnd,msg,wp,lp);
    switch (msg) {
    case WM_CREATE: return w->create() ? 0 : -1;
    case WM_SIZE: if (w->input) w->layout(); return 0;
    case WM_DPICHANGED: {
        w->dpi = HIWORD(wp);
        w->setFonts();
        auto* r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd,nullptr,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE);
        w->layout();
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lp);
        info->ptMinTrackSize = {w->px(350),w->px(255)};
        return 0;
    }
    case WM_NCHITTEST: {
        LRESULT hit = DefWindowProcW(hwnd,msg,wp,lp);
        if (hit != HTCLIENT) return hit;
        POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd,&pt);
        RECT r{}; GetClientRect(hwnd,&r);
        if (pt.y < w->px(50) && pt.x < r.right-w->px(194)) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd,&ps);
        FillRect(dc,&ps.rcPaint,w->paper ? w->paper : GetSysColorBrush(COLOR_WINDOW));
        RECT title{w->px(14),w->px(10),w->px(154),w->px(49)};
        auto old=SelectObject(dc,w->heading);
        SetBkMode(dc,TRANSPARENT); SetTextColor(dc,Ink);
        DrawTextW(dc,kName,-1,&title,DT_SINGLELINE|DT_VCENTER|DT_NOPREFIX);
        SelectObject(dc,old);
        EndPaint(hwnd,&ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLORSTATIC:
        if (reinterpret_cast<HWND>(lp)==w->status) {
            auto dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc,Muted); SetBkColor(dc,Paper);
            return reinterpret_cast<LRESULT>(w->paper);
        }
        break;
    case WM_DRAWITEM: {
        auto* d=reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if (d->CtlID!=Add) break;
        auto brush=CreateSolidBrush((d->itemState&ODS_SELECTED) ? Ink : Accent);
        FillRect(d->hDC,&d->rcItem,brush); DeleteObject(brush);
        auto old=SelectObject(d->hDC,w->font);
        SetTextColor(d->hDC,RGB(255,255,255)); SetBkMode(d->hDC,TRANSPARENT);
        DrawTextW(d->hDC,L"添加",-1,&d->rcItem,DT_CENTER|DT_SINGLELINE|DT_VCENTER);
        SelectObject(d->hDC,old);
        if(d->itemState&ODS_FOCUS) {RECT r=d->rcItem; InflateRect(&r,-3,-3); DrawFocusRect(d->hDC,&r);}
        return TRUE;
    }
    case WM_NOTIFY: {
        auto* h=reinterpret_cast<NMHDR*>(lp);
        if (h->hwndFrom==w->list && h->code==LVN_ITEMCHANGED)
            w->onItemChange(*reinterpret_cast<NMLISTVIEW*>(lp));
        break;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case Add: if (HIWORD(wp)==BN_CLICKED) w->addTask(); return 0;
        case Remove: if (HIWORD(wp)==BN_CLICKED) w->eraseSelected(); return 0;
        case Mode: if (HIWORD(wp)==CBN_SELCHANGE) w->setMode(static_cast<int>(SendMessageW(w->mode,CB_GETCURSEL,0,0))); return 0;
        case Close: if (HIWORD(wp)==BN_CLICKED) PostMessageW(hwnd,WM_CLOSE,0,0); return 0;
        }
        break;
    case StartDesktop: w->setMode(1); return 0;
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int) {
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
    HANDLE unique = w.dataDirectory.empty()
        ? CreateMutexW(nullptr, FALSE, L"Local\\DesktopTodoWidget.Native.1") : nullptr;
    if (unique && GetLastError()==ERROR_ALREADY_EXISTS) {
        if (auto other=FindWindowW(kClass,nullptr)) {
            if (IsIconic(other)) ShowWindow(other,SW_RESTORE);
            SetForegroundWindow(other);
        }
        CloseHandle(unique);
        return 0;
    }
    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_LISTVIEW_CLASSES|ICC_STANDARD_CLASSES};
    if (!InitCommonControlsEx(&controls)) return 1;
    WNDCLASSEXW wc{};
    wc.cbSize=sizeof(wc); wc.hInstance=instance; wc.lpfnWndProc=WindowProc; wc.lpszClassName=kClass;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    wc.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(1)); wc.hIconSm=wc.hIcon;
    if (!RegisterClassExW(&wc)) return 1;
    RECT area{};
    SystemParametersInfoW(SPI_GETWORKAREA,0,&area,0);
    const int dpi=effectiveDpi(GetDesktopWindow());
    const int height=std::min<int>(area.bottom-area.top,MulDiv(410,dpi,96));
    const int width=std::min<int>(area.right-area.left,MulDiv(410,dpi,96));
    const int x=std::max<int>(area.left,area.right-width-MulDiv(28,dpi,96));
    const int y=std::max<int>(area.top,area.top+MulDiv(40,dpi,96));
    if (!CreateWindowExW(WS_EX_TOOLWINDOW,kClass,kName,WS_POPUP|WS_THICKFRAME|WS_CLIPCHILDREN,
                         x,y,width,height,nullptr,nullptr,instance,&w)) return 1;
    ShowWindow(w.hwnd,SW_SHOWNORMAL);
    UpdateWindow(w.hwnd);
    PostMessageW(w.hwnd,StartDesktop,0,0);
    MSG m{};
    while (GetMessageW(&m,nullptr,0,0)>0) {
        if (m.message==WM_KEYDOWN && m.hwnd==w.input && m.wParam==VK_RETURN) {w.addTask();continue;}
        if (m.message==WM_KEYDOWN && m.hwnd==w.list && m.wParam==VK_DELETE) {w.eraseSelected();continue;}
        if (m.message==WM_KEYDOWN && m.wParam==VK_TAB && IsDialogMessageW(w.hwnd,&m)) continue;
        TranslateMessage(&m); DispatchMessageW(&m);
    }
    if (unique) CloseHandle(unique);
    return static_cast<int>(m.wParam);
}
