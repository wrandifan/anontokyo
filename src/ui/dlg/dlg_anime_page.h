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

#include <windows.h>

namespace ui {

// A full page for one anime, laid over the content area: cover, titles, play
// button, an episode list with what is on disk, and the list entry. It reads
// the list; editing stays in the older details dialog ("Edit list entry").
class AnimePage {
public:
  // Tabs: 0 overview, 1 my list, 2 local, 3 songs.
  // Shows the page (creating it the first time). `playing_episode` > 0 means it is the Now Playing
  // page: no Back button, and that episode is marked.
  void Open(int anime_id, int playing_episode = 0, int tab = 0);
  void Close();
  bool IsOpen() const;
  int GetId() const { return anime_id_; }
  int GetTab() const { return tab_; }
  // Back arrow / Esc: one step back in the history (the page it was opened from), else just close
  void Back();
  void SetPosition(const RECT& rect);  // called when the content area moves
  HWND GetWindowHandle() const { return view_; }

  LRESULT ViewProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

private:
  struct Hit {
    enum Kind { Back, Play, Folder, Edit, Episode, Tab, Save, SetStatus, AddStatus, ProgressStep, ScoreStep, MarkEpisode, AniList } kind;
    RECT rect;  // content coordinates
    int value = 0;
  };

  void Create();
  void EnsureBackend();   // the (hidden) details dialog that owns the list-entry, local and songs pages
  void ApplyTab(int tab);
  void MovePages();
  HWND ActivePage() const;          // the older page of the current tab, if it is hosted here
  bool NeedsList() const;           // the current tab edits a list entry that does not exist yet
  void AddToList(int status);
  void ScrollTo(int position);
  void UpdateCache(HDC hdc, int cover_w, int cover_h, COLORREF fallback);
  void NotifyListChanged(int anime_id);
  void Paint(HDC hdc, const RECT& client);
  void UpdateScrollbar(int client_height);

  HWND view_ = nullptr;
  int anime_id_ = 0, scroll_ = 0, content_height_ = 0, playing_ = 0, tab_ = 0;
  RECT page_rect_{};
  bool hosted_ = false;
  std::vector<Hit> hits_;
  RECT rect_{};
  bool missing_cover_ = false;
  // Work that is too slow to repeat on every repaint: redone when the anime or its cover image changes
  int cache_id_ = 0;
  HBITMAP cache_source_ = nullptr, cache_cover_ = nullptr;
  SIZE cache_size_{};
  COLORREF tint_ = 0;
  std::wstring synopsis_source_, synopsis_;
  HFONT font_ = nullptr, bold_ = nullptr, small_ = nullptr, heading_ = nullptr, title_ = nullptr, symbol_ = nullptr;
};

extern AnimePage DlgAnimePage;

}  // namespace ui
