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
#include <vector>

#include <windows/win/dialog.h>

namespace ui {

// The Home page: horizontal rows of covers (continue watching, airing soon,
// recently updated, plan to watch), built from the user's list.
class HomeDialog : public win::Dialog {
public:
  INT_PTR DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
  BOOL OnInitDialog();
  void OnSize(UINT uMsg, UINT nType, SIZE size);

  LRESULT ViewProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

private:
  struct Card {
    int anime_id = 0;
    std::wstring title, subtitle;
    bool ready = false;  // the next episode is on disk: shows a play button
    RECT rect{};         // content coordinates (before scrolling), scrolling of its row not applied
  };
  struct Section {
    std::wstring title, empty_text;
    std::vector<Card> cards;
    int offset = 0, max_offset = 0;
    int top = 0;  // content y of the section header
    RECT left{}, right{}, row{};
  };

  void Rebuild();
  void Layout();
  void UpdateScrollbar();
  void Paint(HDC hdc, const RECT& client);
  void ScrollRow(Section& section, int direction);
  void LoadAiringSoon(Section& section);

  HWND view_ = nullptr;
  std::vector<Section> sections_;
  int content_height_ = 0, scroll_ = 0;
  bool missing_covers_ = false;
  HFONT font_ = nullptr, bold_ = nullptr, small_ = nullptr, heading_ = nullptr, title_ = nullptr, symbol_ = nullptr;
};

extern HomeDialog DlgHome;

}  // namespace ui
