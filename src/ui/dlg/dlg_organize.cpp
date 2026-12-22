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

#include "ui/dlg/dlg_organize.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <sstream>
#include <thread>


#include "base/file.h"
#include "base/format.h"
#include "ui/dlg/dlg_input.h"
#include "base/gfx.h"
#include "base/json.h"
#include "base/string.h"
#include "media/anime_db.h"
#include "media/anime_item.h"
#include "media/anime_util.h"
#include "organize/anilist_catalog.h"
#include "organize/catalog.h"
#include "organize/matcher.h"
#include "organize/path_map.h"
#include "organize/relations.h"
#include "taiga/path.h"
#include "taiga/resource.h"
#include "taiga/settings.h"
#include "track/scanner.h"
#include "ui/dlg/dlg_main.h"
#include "ui/dlg/dlg_review.h"
#include "ui/hato.h"
#include "ui/tasks.h"
#include "ui/ui.h"

#pragma comment(lib, "mpr.lib")

namespace ui {

OrganizeDialog DlgOrganize;

namespace {

namespace fs = std::filesystem;

enum Mode { kOrganize = 0, kFix = 1, kDedupe = 2, kMissing = 3, kAudit = 4 };

const wchar_t* ModeName(int mode) {
  switch (mode) {
    case kOrganize: return L"organize";
    case kFix: return L"fix";
    case kMissing: return L"missing";
    case kAudit: return L"audit";
    default: return L"dedupe";
  }
}

std::wstring DataFile(const wchar_t* name) { return taiga::GetPath(taiga::Path::Data) + name; }

// A mapped network drive (Z:) and its share path (\\server\share) are the same place.
organize::PathMap MakePathMap() {
  organize::PathMap map;
  for (wchar_t letter = L'A'; letter <= L'Z'; ++letter) {
    const wchar_t drive[3] = {letter, L':', 0};
    if (::GetDriveTypeW((std::wstring(drive) + L"\\").c_str()) != DRIVE_REMOTE) continue;
    wchar_t remote[MAX_PATH];
    DWORD size = MAX_PATH;
    if (::WNetGetConnectionW(drive, remote, &size) == NO_ERROR) map.AddAlias(remote, drive);
  }
  return map;
}

struct Outcome {
  organize::Plan plan;
  std::wstring error;
  fs::path undo_file;
  std::vector<organize::Move> applied;  // from = where it is now, to = where it was
};

// Runs on a worker thread. `apply` moves the files (each move logged first).
Outcome RunMode(int mode, bool apply, const std::wstring& root, const std::wstring& relations_path,
                const std::wstring& cache_path, const fs::path& undo_file) {
  Outcome out;
  organize::Options options;
  options.root = root;
  options.skip_folders = organize::Options::DefaultSkipFolders();
  ApplyOrganizerSettings(options);

  std::unique_ptr<organize::UndoLog> undo;
  if (apply) {
    std::error_code ec;
    fs::create_directories(undo_file.parent_path(), ec);
    undo = std::make_unique<organize::UndoLog>(undo_file);
    options.undo = undo.get();
    out.undo_file = undo_file;
  }

  organize::MatchCache cache;
  cache.Load(cache_path);
  organize::AniListCatalog catalog, lookup;
  organize::Matcher matcher(catalog, cache);
  const auto relations = organize::Relations::Load(relations_path);

  switch (mode) {
    case kOrganize: out.plan = organize::PlanOrganize(options, matcher, relations); break;
    case kFix: out.plan = organize::PlanFix(options, matcher, lookup, relations); break;
    case kMissing:
    case kAudit: {  // read-only reports: shown as lines
      auto report = mode == kMissing ? organize::RunMissing(options, lookup, relations)
                                     : organize::RunAudit(options, lookup, relations);
      out.plan.log = report.lines;
      out.plan.findings = report.findings;
      break;
    }
    default: out.plan = organize::PlanDedupe(options); break;
  }
  cache.Save(cache_path);
  if (apply) {
    std::wstring error;
    organize::UndoLog::Load(undo_file, &out.applied, &error);
  }
  return out;
}

// Points anime folders at their new location after folders were renamed or moved.
void Relink(const std::vector<organize::Move>& entries, bool reverse) {
  const auto map = MakePathMap();
  for (const auto& entry : entries) {
    std::error_code ec;
    const auto& now = reverse ? entry.to : entry.from;     // where the folder is after the operation
    const auto& before = reverse ? entry.from : entry.to;  // where it was
    if (!fs::is_directory(now, ec)) continue;
    for (auto& [id, item] : anime::db.items) {
      const auto folder = item.GetFolder();
      if (!folder.empty() && map.Key(folder) == map.Key(before)) item.SetFolder(now.wstring());
    }
  }
}

}  // namespace

void OrganizeDialog::Show(HWND parent) {
  Create(IDD_ORGANIZE, parent, true);
}

BOOL OrganizeDialog::OnInitDialog() {
  list_.Attach(GetDlgItem(IDC_LIST_ORGANIZE));
  list_.SetExtendedStyle(LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT | LVS_EX_INFOTIP | LVS_EX_LABELTIP);
  list_.SetTheme();
  list_.InsertColumn(0, ScaleX(90), ScaleX(60), LVCFMT_LEFT, L"Action");
  list_.InsertColumn(1, ScaleX(330), ScaleX(100), LVCFMT_LEFT, L"From");
  list_.InsertColumn(2, ScaleX(330), ScaleX(100), LVCFMT_LEFT, L"To");

  AddComboString(IDC_COMBO_ORGANIZE_MODE, L"Organize new files into Year\\Season\\Show");
  AddComboString(IDC_COMBO_ORGANIZE_MODE, L"Fix organized folders (names, misfiled episodes)");
  AddComboString(IDC_COMBO_ORGANIZE_MODE, L"Move duplicate episodes aside");
  AddComboString(IDC_COMBO_ORGANIZE_MODE, L"Report: missing episodes (read only)");
  AddComboString(IDC_COMBO_ORGANIZE_MODE, L"Report: folder names vs AniList (read only)");
  SetComboSelection(IDC_COMBO_ORGANIZE_MODE, 0);

  CheckDlgButton(IDC_CHECK_ORGANIZE_AUTO, GetAutoOrganize());
  EnableDlgItem(IDC_BUTTON_ORGANIZE_APPLY, FALSE);
  SetDlgItemText(IDC_STATIC_ORGANIZE_INFO,
                 L"Press Preview to see what would change. Nothing is moved until you press Apply.");
  return TRUE;
}

void OrganizeDialog::OnCancel() {
  if (!busy_) EndDialog(IDCANCEL);
}

BOOL OrganizeDialog::OnCommand(WPARAM wParam, LPARAM lParam) {
  switch (LOWORD(wParam)) {
    case IDC_COMBO_ORGANIZE_MODE:
      if (HIWORD(wParam) == CBN_SELCHANGE) {
        previewed_ = false;
        EnableDlgItem(IDC_BUTTON_ORGANIZE_APPLY, FALSE);
      }
      return TRUE;
    case IDC_CHECK_ORGANIZE_AUTO:
      SetAutoOrganize(IsDlgButtonChecked(IDC_CHECK_ORGANIZE_AUTO) != 0);
      return TRUE;
    case IDC_BUTTON_ORGANIZE_PREVIEW:
      Preview();
      return TRUE;
    case IDC_BUTTON_ORGANIZE_APPLY:
      Apply();
      return TRUE;
    case IDC_BUTTON_ORGANIZE_UNDO:
      Undo();
      return TRUE;
    case IDC_BUTTON_ORGANIZE_SETTINGS:
      Settings();
      return TRUE;
  }
  return FALSE;
}

void OrganizeDialog::SetBusy(bool busy, const std::wstring& status) {
  busy_ = busy;
  EnableDlgItem(IDC_BUTTON_ORGANIZE_PREVIEW, !busy);
  EnableDlgItem(IDC_BUTTON_ORGANIZE_UNDO, !busy);
  EnableDlgItem(IDC_COMBO_ORGANIZE_MODE, !busy);
  EnableDlgItem(IDC_BUTTON_ORGANIZE_APPLY, !busy && previewed_);
  EnableDlgItem(IDCANCEL, !busy);
  SetDlgItemText(IDC_STATIC_ORGANIZE_INFO, status.c_str());
}

void OrganizeDialog::ShowItems(const organize::Plan& plan) {
  list_.DeleteAllItems();
  int row = 0;
  for (const auto& item : plan.items) {
    const int r = list_.InsertItem(row++, -1, -1, 0, nullptr, StrToWstr(item.reason).c_str(), 0);
    list_.SetItem(r, 1, item.move.from.c_str());
    list_.SetItem(r, 2, item.move.to.c_str());
  }
  if (plan.items.empty())
    for (const auto& line : plan.log) {
      const int r = list_.InsertItem(row++, -1, -1, 0, nullptr, L"", 0);
      list_.SetItem(r, 1, line.c_str());
    }
}

void OrganizeDialog::Preview() {
  const auto folders = taiga::settings.GetLibraryFolders();
  if (folders.empty()) {
    SetDlgItemText(IDC_STATIC_ORGANIZE_INFO, L"No library folder is set (Settings > Library > Folders).");
    return;
  }
  const int mode = static_cast<int>(GetComboSelection(IDC_COMBO_ORGANIZE_MODE));
  previewed_ = false;
  list_.DeleteAllItems();
  SetBusy(true, L"Working out the plan (matching names against AniList can take a while)...");
  SetTask(L"organize", L"Organize: previewing...");

  const std::wstring root = folders.front();
  const std::wstring relations = taiga::GetPath(taiga::Path::DatabaseAnimeRelations);
  const std::wstring cache = DataFile(L"anilist_cache.json");
  std::thread([this, mode, root, relations, cache]() {
    auto outcome = std::make_shared<Outcome>(RunMode(mode, false, root, relations, cache, {}));
    PostToUi([this, mode, outcome]() {
      EndTask(L"organize");
      previewed_ = !outcome->plan.items.empty();
      previewed_mode_ = mode;
      ShowItems(outcome->plan);
      const auto count = outcome->plan.items.size();
      const bool report = mode == kMissing || mode == kAudit;
      std::wstring text = report ? L"Report ready ({} lines). Nothing is changed by reports."_format(outcome->plan.log.size())
                          : count ? L"{} change(s) planned."_format(count) : L"Nothing to change.";
      if (!report && !outcome->plan.findings.empty())
        text += L" {} item(s) need your decision (see the Review page)."_format(outcome->plan.findings.size());
      if (!report && count) text += L" Press Apply to do them; each move is written to an undo log first.";
      SetBusy(false, text);
    });
  }).detach();
}

void OrganizeDialog::Apply() {
  if (!previewed_) return;
  const auto folders = taiga::settings.GetLibraryFolders();
  if (folders.empty()) return;
  const int mode = previewed_mode_;
  const wchar_t* name = ModeName(mode);
  const std::wstring question = L"Apply the previewed changes ({})?\n\nFiles are moved, never overwritten, and "
                                L"every move is logged so you can undo the run."_format(name);
  if (::MessageBox(GetWindowHandle(), question.c_str(), L"Organize", MB_YESNO | MB_ICONQUESTION) != IDYES) return;

  previewed_ = false;
  SetBusy(true, L"Applying...");
  SetTask(L"organize", L"Organize: applying...");
  const std::wstring root = folders.front();
  const std::wstring relations = taiga::GetPath(taiga::Path::DatabaseAnimeRelations);
  const std::wstring cache = DataFile(L"anilist_cache.json");
  const auto stamp = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  const fs::path undo_file = fs::path(DataFile(L"undo")) / (std::wstring(name) + L"-" + std::to_wstring(stamp) + L".json");
  std::thread([this, mode, root, relations, cache, undo_file]() {
    auto outcome = std::make_shared<Outcome>(RunMode(mode, true, root, relations, cache, undo_file));
    PostToUi([this, outcome]() {
      EndTask(L"organize");
      Relink(outcome->applied, false);
      const auto moved = outcome->applied.size();
      std::wstring text = L"Done: {} move(s)."_format(moved);
      if (moved) text += L" Undo log: " + outcome->undo_file.filename().wstring();
      SetBusy(false, text);
      list_.DeleteAllItems();
      if (moved) {
        ChangeStatusText(L"Re-linking anime folders...");
        ::ScanAvailableEpisodes(true);  // finds the folders of shows that were just created
        ui::ClearStatusText();
        if (DlgReview.IsWindow()) DlgReview.StartScan();
      }
    });
  }).detach();
}

namespace {

// data\organizer.json
Json LoadOrganizerJson() {
  std::string content;
  Json json;
  if (ReadFromFile(DataFile(L"organizer.json"), content) && JsonParseString(content, json) && json.is_object())
    return json;
  return Json::object();
}

std::vector<std::wstring> SplitList(const std::wstring& text) {
  std::vector<std::wstring> parts;
  std::wstringstream stream(text);
  for (std::wstring part; std::getline(stream, part, L',');) {
    Trim(part);
    if (!part.empty()) parts.push_back(part);
  }
  return parts;
}

std::vector<std::wstring> ListSetting(const Json& json, const char* key) {
  std::vector<std::wstring> list;
  if (json.contains(key) && json[key].is_array())
    for (const auto& item : json[key])
      if (item.is_string()) list.push_back(StrToWstr(item.get<std::string>()));
  return list;
}

}  // namespace

void ApplyOrganizerSettings(organize::Options& options) {
  const auto json = LoadOrganizerJson();
  if (const auto groups = ListSetting(json, "preferred_groups"); !groups.empty())
    options.preferred_groups = groups;
  for (const auto& folder : ListSetting(json, "skip_folders")) options.skip_folders.insert(folder);
}

// Release-group order for duplicates, folders to skip, auto-organize interval.
void OrganizeDialog::Settings() {
  enum : UINT { kGroups = 1, kSkip = 2, kInterval = 3 };
  HMENU menu = ::CreatePopupMenu();
  ::AppendMenu(menu, MF_STRING, kGroups, L"Preferred release groups for duplicates...");
  ::AppendMenu(menu, MF_STRING, kSkip, L"Folders to skip...");
  ::AppendMenu(menu, MF_STRING, kInterval, L"Auto-organize interval...");
  RECT rc{};
  ::GetWindowRect(GetDlgItem(IDC_BUTTON_ORGANIZE_SETTINGS), &rc);
  const UINT choice = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, rc.left, rc.bottom, 0,
                                       GetWindowHandle(), nullptr);
  ::DestroyMenu(menu);
  if (!choice) return;

  auto json = LoadOrganizerJson();
  InputDialog dlg;
  if (choice == kGroups) {
    auto groups = ListSetting(json, "preferred_groups");
    if (groups.empty()) groups = organize::Options{}.preferred_groups;
    dlg.title = L"Preferred release groups";
    dlg.info = L"When an episode exists twice, the copy from the first listed group stays (separate with commas). "
               L"Copies are only resolved when every copy is from a listed group:";
    dlg.text = Join(groups, L", ");
    dlg.Show(GetWindowHandle());
    if (dlg.result != IDOK) return;
    json["preferred_groups"] = Json::array();
    for (const auto& g : SplitList(dlg.text)) json["preferred_groups"].push_back(WstrToStr(g));
  } else if (choice == kSkip) {
    dlg.title = L"Folders to skip";
    dlg.info = L"Folder names (inside the library folder) that are never touched, besides the built-in ones. "
               L"A folder containing a file named .noorganize is skipped too (separate with commas):";
    dlg.text = Join(ListSetting(json, "skip_folders"), L", ");
    dlg.Show(GetWindowHandle());
    if (dlg.result != IDOK) return;
    json["skip_folders"] = Json::array();
    for (const auto& g : SplitList(dlg.text)) json["skip_folders"].push_back(WstrToStr(g));
  } else {
    dlg.title = L"Auto-organize interval";
    dlg.info = L"Minutes between checks for new files (while anontokyo is running):";
    dlg.SetNumbers(true, 5, 1440, json.value("auto_minutes", 15));
    dlg.Show(GetWindowHandle());
    if (dlg.result != IDOK) return;
    json["auto_minutes"] = std::max(5, _wtoi(dlg.text.c_str()));
  }
  SaveToFile(json.dump(1), DataFile(L"organizer.json"));
  SetDlgItemText(IDC_STATIC_ORGANIZE_INFO, L"Saved. It applies to the next preview or run.");
}

void OrganizeDialog::Undo() {
  wchar_t file[MAX_PATH] = L"";
  const std::wstring dir = DataFile(L"undo");
  OPENFILENAMEW ofn{sizeof(ofn)};
  ofn.hwndOwner = GetWindowHandle();
  ofn.lpstrFilter = L"Undo logs (*.json)\0*.json\0\0";
  ofn.lpstrFile = file;
  ofn.nMaxFile = MAX_PATH;
  ofn.lpstrInitialDir = dir.c_str();
  ofn.lpstrTitle = L"Choose the run to undo";
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
  if (!::GetOpenFileNameW(&ofn)) return;

  const fs::path log_file = file;
  const std::wstring question = L"Undo every move recorded in\n{}\n\nFiles are moved back; anything that is "
                                L"missing or whose old place is taken is left alone."_format(log_file.filename().wstring());
  if (::MessageBox(GetWindowHandle(), question.c_str(), L"Organize", MB_YESNO | MB_ICONQUESTION) != IDYES) return;

  previewed_ = false;
  SetBusy(true, L"Undoing...");
  SetTask(L"organize", L"Organize: undoing...");
  std::thread([this, log_file]() {
    std::vector<organize::Move> entries;
    std::wstring error;
    organize::UndoLog::Load(log_file, &entries, &error);
    auto result = std::make_shared<organize::UndoResult>(organize::UndoMoves(log_file));
    PostToUi([this, entries, result]() {
      EndTask(L"organize");
      Relink(entries, true);
      std::wstring text = L"Restored {} file(s), left {} alone."_format(result->restored, result->skipped);
      if (!result->messages.empty()) text += L" " + result->messages.front();
      SetBusy(false, text);
      list_.DeleteAllItems();
      if (DlgReview.IsWindow()) DlgReview.StartScan();
    });
  }).detach();
}

////////////////////////////////////////////////////////////////////////////////
// Pipeline

namespace {

std::atomic<bool> auto_enabled{false}, auto_running{false}, auto_started{false}, auto_warned{false};
constexpr size_t kAutoMaxMoves = 200;  // more than this waits for a person

void LoadAutomation() {
  std::string content;
  Json json;
  if (ReadFromFile(DataFile(L"automation.json"), content) && JsonParseString(content, json) && json.is_object())
    auto_enabled = json.value("auto_organize", false);
}

void RunAutoOnce() {
  if (!auto_enabled || auto_running.exchange(true)) return;
  const auto folders = taiga::settings.GetLibraryFolders();
  if (folders.empty() || DlgOrganize.IsWindow()) {  // the dialog is open: let the person drive
    auto_running = false;
    return;
  }
  const std::wstring root = folders.front();
  const std::wstring relations = taiga::GetPath(taiga::Path::DatabaseAnimeRelations);
  const std::wstring cache = DataFile(L"anilist_cache.json");
  std::thread([root, relations, cache]() {
    std::error_code ec;
    if (!fs::exists(root, ec)) {  // share not connected
      auto_running = false;
      return;
    }
    const auto preview = RunMode(kOrganize, false, root, relations, cache, {});
    const size_t waiting = preview.plan.items.size();
    if (waiting == 0) {
      auto_running = false;
      return;
    }
    if (waiting > kAutoMaxMoves) {
      if (!auto_warned.exchange(true))
        PostToUi([waiting]() { ChangeStatusText(L"Auto-organize: {} files are waiting. That is a lot, so open Review > Organize to check them first."_format(waiting)); });
      auto_running = false;
      return;
    }
    const auto stamp = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const fs::path undo_file = fs::path(DataFile(L"undo")) / (L"auto-" + std::to_wstring(stamp) + L".json");
    auto outcome = std::make_shared<Outcome>(RunMode(kOrganize, true, root, relations, cache, undo_file));
    PostToUi([outcome]() {
      Relink(outcome->applied, false);
      const auto moved = outcome->applied.size();
      if (moved) {
        ChangeStatusText(L"Auto-organize: filed {} new file(s). Undo log: {}"_format(moved, outcome->undo_file.filename().wstring()));
        ::ScanAvailableEpisodes(true);  // links folders of new shows, marks episodes available
        if (DlgReview.IsWindow()) DlgReview.StartScan();
      }
      auto_running = false;
    });
  }).detach();
}

}  // namespace

bool GetAutoOrganize() {
  if (!auto_started) LoadAutomation();
  return auto_enabled;
}

void SetAutoOrganize(bool enabled) {
  auto_enabled = enabled;
  Json json = Json::object();
  json["auto_organize"] = enabled;
  SaveToFile(json.dump(1), DataFile(L"automation.json"));
  if (enabled) StartAutomation();
}

// A background thread wakes every 15 minutes (first check 2 minutes after start)
// and runs one round on the UI thread's say-so.
void StartAutomation() {
  LoadAutomation();
  if (!auto_enabled || auto_started.exchange(true)) return;
  std::thread([]() {
    std::this_thread::sleep_for(std::chrono::minutes(2));
    for (;;) {
      PostToUi([]() { RunAutoOnce(); });
      std::this_thread::sleep_for(std::chrono::minutes(std::max(5, LoadOrganizerJson().value("auto_minutes", 15))));
    }
  }).detach();
}

}  // namespace ui
