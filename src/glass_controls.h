#pragma once

#include <windows.h>

class WidgetSurface;

namespace glass {

enum class ButtonKind { Mode, Close, Add, Remove, Undo };

// Installs visuals on an existing native BS_OWNERDRAW button.
bool attachButton(HWND button, ButtonKind kind);
bool attachEntryHint(HWND edit, WidgetSurface& surface, const wchar_t* hint);
// WM_CTLCOLOREDIT calls entryColors, including during native text-mask capture.
HBRUSH entryColors(HWND edit, HDC dc, WidgetSurface& surface);
// Destination origin is the edit's top-left. The result uses premultiplied alpha.
bool paintEntry(HWND edit, WidgetSurface& surface, HDC destination, bool includeCaret);
bool drawButton(const DRAWITEMSTRUCT& item, WidgetSurface& surface, bool animate);
const wchar_t* modeLabel(int mode);
void setModeLabel(HWND button, int mode);
int chooseMode(HWND button, int mode);

} // namespace glass
