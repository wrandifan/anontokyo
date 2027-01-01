/*
** anontokyo, a fork of Taiga 1.4.1
** Copyright (C) 2010-2021, Eren Okka (Taiga)
** Copyright (C) 2026, anontokyo contributors
**
** This program is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 3 of the License, or
** (at your option) any later version.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include <string>

#include <windows.h>

namespace ui {
namespace dark {

// mode: "system" (follow the Windows app setting), "light" or "dark". Call once at startup, before
// any window is created; it installs a hook that themes every window and control created later.
void Init(const std::wstring& mode);
bool Enabled();

COLORREF Background();  // dialogs and panels
COLORREF Surface();     // edit boxes, lists
COLORREF Text();
COLORREF DimText();

// GetSysColor, but with the dark palette for the face/window/text colours when dark mode is on
COLORREF SysColor(int index);
// A light highlight colour (row tints and the like) turned into a dark equivalent when dark mode is on
COLORREF Adapt(COLORREF light);
// The Windows accent colour (a blue when it cannot be read)
COLORREF Accent();
// Black or white, whichever reads better on the accent colour
COLORREF AccentText();

// Themes a control (and its children) again. Call after code that sets a visual style of its own
// (SetWindowTheme), which would otherwise put the light version back.
void Reapply(HWND hwnd);

}  // namespace dark
}  // namespace ui
