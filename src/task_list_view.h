#pragma once
#include "glass_canvas.h"
#include <array>
#include <commctrl.h>
#include <string>
#include <vector>
#include <windows.h>

struct Task;
class WidgetSurface;
namespace Gdiplus {
class Font;
}

namespace glass {

class TaskListView {
public:
    TaskListView() = default;
    TaskListView(const TaskListView&) = delete;
    TaskListView& operator=(const TaskListView&) = delete;
    ~TaskListView();

    bool attach(HWND list, const std::vector<Task>& tasks, WidgetSurface& surface);
    void configure(const Theme& theme, int dpi, HFONT font, bool animate);
    void setCompact(bool compact);
    static constexpr UINT ToggleCompleted = WM_APP + 0x165;
    void project(bool expanded);
    int rowCount() const { return static_cast<int>(visible_.size()); }
    int taskIndex(int row) const;
    int rowForTask(int index) const;
    int headingRow() const { return heading_; }
    bool expanded() const { return expanded_; }

    bool onNotify(const NMHDR* notification, LRESULT& result);
    void completionChanged(int row, bool done);
    void refreshed();

private:
    struct Transition {
        long long id;
        int row;
        float from, to;
        ULONGLONG start;
        float value(ULONGLONG now) const;
    };

    HWND list_{}, tip_{};
    const std::vector<Task>* tasks_{};
    WidgetSurface* surface_{};
    Theme theme_{};
    HFONT font_{}, sourceFont_{};
    HIMAGELIST spacer_{}, previousImages_{};
    int dpi_ = 96, tipRow_ = -1;
    bool animate_ = false, ticking_ = false, compact_ = false;
    long long pressedId_ = 0;
    DWORD lastActionReleaseTime_ = 0;
    bool pressed_ = false, pressedHeading_ = false, lastClickWasAction_ = false, discardActionUp_ = false;
    bool expanded_ = false;
    int heading_ = -1;
    std::vector<int> visible_; // Index into tasks_; -1 is the completed-section heading.
    std::vector<Transition> transitions_;
    std::wstring tipText_;
    // Selected, pressed, and completed variants of the small checkbox.
    std::array<std::vector<DWORD>, 8> checkPixels_;
    std::array<std::vector<DWORD>, 4> chevronPixels_;
    std::vector<DWORD> emptyPixels_;

    int px(int dip) const { return MulDiv(dip, dpi_, 96); }
    static LRESULT CALLBACK subclass(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    void release();
    void adjustRowHeight();
    void stopAnimations();
    void advance();
    int hitRow(POINT p, bool checkOnly) const;
    void updateTip(POINT p);
    void hideTip();
    void drawRow(Gdiplus::Graphics& g, const Gdiplus::Font& font, int row, int width, int height);
    float drawCheck(Gdiplus::Graphics& g, const Task& task, int height, bool selected,
                    COLORREF muted, COLORREF accent);
    void drawChevron(Gdiplus::Graphics& g, int height, bool selected, COLORREF ink);
    void drawEmpty(Gdiplus::Graphics& g, const Gdiplus::Font& font, int width, int height);
    void paint(HDC dc, const RECT& clip);
};

} // namespace glass
