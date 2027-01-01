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

  void ShowMenu(int media_id, POINT screen);  // right-click menu of a card
  void FetchThen(int media_id, bool menu);      // get an unknown show's details, then open it or its menu
  void OpenAnime(int media_id);   // the anime page; a show that is not in the local database is fetched first
  void LoadWeek(bool force);
  void Rebuild();                 // filters the week, then Layout()
  void Layout();                  // positions the filtered cards
  void ScrollTo(int x, int y);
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
  int content_height_ = 0, scroll_ = 0, scroll_x_ = 0, column_width_ = 0;
  bool loading_ = false;
  int pending_open_ = 0, pending_tries_ = 0;
  bool pending_menu_ = false;
  POINT pending_point_{};
  int load_token_ = 0;
  std::map<int, std::unique_ptr<base::Image>> covers_;
  bool covers_busy_ = false;
  std::set<int> cover_checked_;  // looked for (and fetched if missing) this session
  std::set<int> cover_have_;     // file present under data\schedule\covers

  HFONT font_ = nullptr, bold_ = nullptr, small_ = nullptr, symbol_ = nullptr;
};

extern ScheduleDialog DlgSchedule;

}  // namespace ui
