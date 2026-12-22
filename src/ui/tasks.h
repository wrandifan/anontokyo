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

namespace ui {

// A small panel at the bottom right of the main window with one row (text and its
// own progress bar) for every running background task. UI thread only.
//
// `key` names the task ("hato", "embed", "review"); setting it again updates the
// row. `total` 0 means unknown (animated bar).
void SetTask(const std::wstring& key, const std::wstring& text, size_t done = 0, size_t total = 0);

// Removes the row; the panel goes away when no task is left.
void EndTask(const std::wstring& key);

}  // namespace ui
