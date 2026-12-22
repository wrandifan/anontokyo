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

#include <ctime>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "base/gfx.h"
#include "organize/airing.h"
#include <windows/win/dialog.h>

namespace ui {

// The Schedule page: a LiveChart-style week of airing episodes (from AniList's
// public schedule), with toggles for the statuses on the user's list.
class ScheduleDialog : public win::Dialog {
public:
  ScheduleDialog() {}
  ~ScheduleDialog() {}

  INT_PTR DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
  BOOL OnCommand(WPARAM wParam, LPARAM lParam);
  BOOL OnInitDialog();
  void OnSize(UINT uMsg, UINT nType, SIZE size);

  LRESULT ViewProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

private:
  struct Card {
    const organize::Airing* airing;
    RECT rect;  // in content coordinates (before scrolling)
  };

  void LoadWeek(bool force);
  void Rebuild();                 // filters and positions the cards
  void UpdateScrollbar();
  void Paint(HDC hdc, const RECT& client);
  void LoadFilters();
  void SaveFilters() const;
  void UpdateWeekLabel();
  void DownloadCovers();
  base::Image* CoverFor(int media_id);
  bool Visible(const organize::Airing& airing) const;

  HWND view_ = nullptr;
  int week_offset_ = 0;
  std::time_t week_start_ = 0, week_end_ = 0;
  std::vector<organize::Airing> all_;
  std::vector<Card> cards_;
  int content_height_ = 0, scroll_ = 0, column_width_ = 0;
  bool loading_ = false;
  int load_token_ = 0;
  std::map<int, std::unique_ptr<base::Image>> covers_;
  bool covers_busy_ = false;
  std::set<int> cover_failed_;

  HFONT font_ = nullptr, bold_ = nullptr, small_ = nullptr, symbol_ = nullptr;
};

extern ScheduleDialog DlgSchedule;

}  // namespace ui
