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

#include <windows/win/common_controls.h>
#include <windows/win/dialog.h>

#include "organize/mover.h"
#include "organize/planner.h"

namespace ui {

// "Organize...": runs one of the library workflows (organize new files, fix
// organized folders, move duplicates aside) as a preview first, applies it with an
// undo log, re-links the anime folders and rescans. Also undoes an earlier run.
class OrganizeDialog : public win::Dialog {
public:
  OrganizeDialog() {}
  ~OrganizeDialog() {}

  BOOL OnInitDialog();
  BOOL OnCommand(WPARAM wParam, LPARAM lParam);
  void OnCancel();

  void Show(HWND parent);

private:
  void Preview();
  void Apply();
  void Undo();
  void Settings();
  void SetBusy(bool busy, const std::wstring& status);
  void ShowItems(const organize::Plan& plan);

  win::ListView list_;
  bool busy_ = false;
  bool previewed_ = false;
  int previewed_mode_ = -1;
  std::vector<organize::PlanItem> previewed_items_;  // Apply moves nothing else
};

extern OrganizeDialog DlgOrganize;

// Organizer settings from data\organizer.json: which release wins a duplicate
// (best first; copies are only resolved when all are from listed groups), extra
// folders to skip, and how often auto-organize checks (minutes).
void ApplyOrganizerSettings(organize::Options& options);

// The pipeline: while the program runs, new loose files in the library folder are
// organized by themselves (confident matches only, each move undo-logged), then
// folders are re-linked and the library rescanned. Off by default; the setting is
// kept in data\automation.json.
bool GetAutoOrganize();
void SetAutoOrganize(bool enabled);
void StartAutomation();  // called once at start-up

}  // namespace ui
