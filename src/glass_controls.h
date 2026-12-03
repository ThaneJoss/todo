#pragma once

#include <windows.h>

class WidgetSurface;

namespace glass {

enum class ButtonKind { Close, Add, Remove, Undo };

// Installs visuals on an existing native BS_OWNERDRAW button.
bool attachButton(HWND button, ButtonKind kind);
bool attachEntryHint(HWND edit, WidgetSurface& surface, const wchar_t* hint);
// WM_CTLCOLOREDIT calls entryColors, including during native text-mask capture.
HBRUSH entryColors(HWND edit, HDC dc, WidgetSurface& surface);
// Destination origin is the edit's top-left. The result uses premultiplied alpha.
bool paintEntry(HWND edit, WidgetSurface& surface, HDC destination, bool includeCaret);
bool drawButton(const DRAWITEMSTRUCT& item, WidgetSurface& surface, bool animate);
// WM_CONTEXTMENU screen coordinates. {-1, -1} anchors keyboard invocation in the widget.
int chooseMode(HWND owner, int mode, POINT screenPoint);

} // namespace glass
