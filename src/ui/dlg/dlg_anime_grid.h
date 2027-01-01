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

#include <vector>

#include <windows.h>

namespace ui {

// The cover-grid view of the Anime List page (the classic list stays; a
// toggle in the page's corner switches between the two).
class AnimeGrid {
public:
  void Create(HWND parent);
  void SetIds(std::vector<int> ids);   // in the order of the list
  void SetPosition(const RECT& rect);
  void SetToggleRect(const RECT& rect);
  void Show(bool show);
  bool IsVisible() const;
  void Invalidate();
  HWND GetWindowHandle() const { return view_; }
  void SetGridMode(bool grid) { grid_mode_ = grid; ::InvalidateRect(toggle_, nullptr, FALSE); }

  LRESULT ViewProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
  LRESULT ToggleProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

private:
  struct Hit {
    enum Kind { Card, Play } kind;
    RECT rect;
    int id;
  };
  void Paint(HDC hdc, const RECT& client);
  void UpdateScrollbar(int client_height);
  void ContextMenu(int id, POINT screen);

  HWND view_ = nullptr, toggle_ = nullptr;
  std::vector<int> ids_;
  std::vector<Hit> hits_;
  int scroll_ = 0, content_height_ = 0, selected_ = 0;
  int press_id_ = 0;    // card the mouse went down on: a drag starts once it moves
  POINT press_{};
  bool dragging_ = false;
  bool missing_cover_ = false, grid_mode_ = true;
  HFONT font_ = nullptr, bold_ = nullptr, small_ = nullptr, symbol_ = nullptr;
};

extern AnimeGrid DlgAnimeGrid;

}  // namespace ui
