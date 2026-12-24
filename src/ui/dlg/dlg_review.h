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

#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <windows/win/common_controls.h>
#include <windows/win/dialog.h>

#include "organize/planner.h"

namespace ui {

// The Review page: everything the library organizer was not sure about, so
// nothing is decided behind the user's back.
class ReviewDialog : public win::Dialog {
public:
  ReviewDialog() {}
  ~ReviewDialog() {}

  INT_PTR DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
  BOOL OnCommand(WPARAM wParam, LPARAM lParam);
  BOOL OnInitDialog();
  LRESULT OnNotify(int idCtrl, LPNMHDR pnmh);
  void OnSize(UINT uMsg, UINT nType, SIZE size);

  void StartScan();
  void ClearAll();  // empties the list and the dismissed items (Settings > Advanced > Cache)
  int GetOpenCount() const;

private:
  void UpdateProgress();
  void FinishScan(void* result);
  void RefreshList(bool rebuild_filter = true);
  void UpdateCounter();
  bool LoadDismissed();
  void SaveDismissed() const;
  void SaveResults() const;  // data\review_results.json: the list survives a restart
  bool LoadResults();
  static std::wstring KeyOf(const organize::Finding& finding);
  int SelectedFinding() const;  // index into findings_, or -1
  void KeepOne();
  void KeepMany(const std::vector<int>& indexes);
  void SelectAllRows();
  void Decide();  // pick a candidate / put in Unknown for a file with no confident match
  void FetchSubtitles();
  void RebuildKindFilter();
  std::vector<std::string> filter_kinds_;  // combo item i+1 -> kind
  std::wstring DetailsText(const organize::Finding& finding) const;
  std::map<std::wstring, bool> japanese_;  // video path -> has Japanese subtitles

  win::ListView list_;
  std::vector<organize::Finding> findings_;
  std::vector<int> shown_;  // list row -> findings_ index
  std::set<std::wstring> dismissed_;
  std::shared_ptr<struct ScanProgress> progress_;
  bool scanning_ = false;
  bool dismissed_loaded_ = false;
  std::wstring summary_;
};

extern ReviewDialog DlgReview;

}  // namespace ui
