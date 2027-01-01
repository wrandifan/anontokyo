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

#include <filesystem>
#include <string>
#include <vector>

#include <map>

#include <windows/win/dialog.h>

#include "organize/local_files.h"

namespace ui {

// The Library pages: a read-only browser of one library folder (or an overview
// of all of them). Shows linked to an anime appear as covers, other folders as
// tiles, and the files of the current folder as a list.
class LibraryDialog : public win::Dialog {
public:
  INT_PTR DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
  BOOL OnInitDialog();
  void OnSize(UINT uMsg, UINT nType, SIZE size);

  // Opens library folder number `index` (from Settings > Library); -1 shows the overview.
  void SetRoot(int index);
  int GetRoot() const { return root_; }
  // Opens a folder inside one of the library folders (for "browse" links); false when it is in none of them.
  bool OpenPath(const std::wstring& path);
  std::wstring GetPath() const { return path_.wstring(); }
  // Back to a folder the history remembers (does not add to the history)
  void RestoreState(int root, const std::wstring& path);

  LRESULT ViewProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);

private:
  struct Entry {
    std::wstring name;
    bool is_dir = false;
    unsigned long long size = 0;
    FILETIME modified{};
    int anime_id = 0;  // folder linked to an anime of the list
    bool attached_sub = false;  // a subtitle file that belongs to a video next to it (shown with that video)
  };
  struct Hit {
    enum Kind { Back, Up, Crumb, Root, Folder, File, Seasons } kind;
    RECT rect;  // content coordinates
    int value = 0;
  };

  void NavigateTo(const std::filesystem::path& path, bool remember = true);
  void Reload();
  void Paint(HDC hdc, const RECT& client);
  void UpdateScrollbar(int client_height);
  void ScrollTo(int position);
  void OnContextMenu(POINT client_pt);
  void Activate(const Hit& hit, bool double_click);
  std::filesystem::path PathOf(const Entry& entry) const;
  std::filesystem::path RootPath() const;

  HWND view_ = nullptr;
  std::vector<std::wstring> roots_;
  int root_ = -1;
  std::filesystem::path path_;
  std::vector<std::filesystem::path> history_;
  std::vector<Entry> entries_;
  std::map<std::wstring, organize::LocalFile> details_;  // by file name: group, resolution, codecs, subtitles
  bool details_loading_ = false;
  bool loading_ = false;
  bool failed_ = false;
  int token_ = 0;
  int scroll_ = 0, content_height_ = 0;
  std::vector<Hit> hits_;
  bool missing_cover_ = false;
  HFONT font_ = nullptr, bold_ = nullptr, small_ = nullptr, heading_ = nullptr, symbol_ = nullptr, glyph_ = nullptr;
};

extern LibraryDialog DlgLibrary;

}  // namespace ui
