/*
** Taiga
** Copyright (C) 2010-2021, Eren Okka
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

#include <windows/win/dialog.h>

#include <memory>

#include "organize/local_files.h"
#include "organize/songs.h"

namespace ui {

enum class AnimePageType {
  None,
  SeriesInfo,
  MyInfo,
  LocalInfo,
  Songs,
  NotRecognized,
};

class AnimeDialog;

class PageBaseInfo : public win::Dialog {
public:
  PageBaseInfo();
  virtual ~PageBaseInfo() {}

  INT_PTR DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
  BOOL OnClose();
  BOOL OnInitDialog();
  void OnPaint(HDC hdc, LPPAINTSTRUCT lpps);
  void OnSize(UINT uMsg, UINT nType, SIZE size);

  ui::AnimeDialog* parent;

protected:
  int anime_id_;
};

class PageSeriesInfo : public PageBaseInfo {
public:
  void OnSize(UINT uMsg, UINT nType, SIZE size);

  void Refresh(int anime_id, bool connect);
};

class PageMyInfo : public PageBaseInfo {
public:
  BOOL OnCommand(WPARAM wParam, LPARAM lParam);
  LRESULT OnNotify(int idCtrl, LPNMHDR pnmh);
  bool Save();

  void Refresh(int anime_id);
  void RefreshCustomLists();

private:
  bool IsAdvancedScoreInput() const;

  bool start_date_changed_;
  bool finish_date_changed_;
  std::vector<std::wstring> custom_lists_;  // edited, applied on Save()
  bool custom_lists_changed_ = false;
};

class PageLocalInfo : public PageBaseInfo {
public:
  BOOL OnCommand(WPARAM wParam, LPARAM lParam);
  LRESULT OnNotify(int idCtrl, LPNMHDR pnmh);
  bool Save();

  void Refresh(int anime_id);
  void RefreshFansubPreference();
  void RefreshSubtitleGroups();
  void EnsureFiles();  // scans the folder the first time the page is shown

private:
  void RefreshFiles();
  void FillFileList(const std::vector<organize::LocalFile>& files);

  std::vector<organize::LocalFile> files_;
  std::vector<int> missing_;  // episodes not on disk, from the last scan
  bool files_dirty_ = true;
};

class PageSongsInfo : public PageBaseInfo {
public:
  ~PageSongsInfo();
  BOOL OnCommand(WPARAM wParam, LPARAM lParam);
  LRESULT OnNotify(int idCtrl, LPNMHDR pnmh);

  void Refresh(int anime_id);  // marks the list stale; it loads when the tab is shown
  void EnsureLoaded();

private:
  void Load(bool force);
  void Fill();
  void OpenSelected(bool video);

  std::vector<organize::Song> songs_;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  bool dirty_ = true;
  bool loading_ = false;
  int loaded_id_ = 0;
};

}  // namespace ui
