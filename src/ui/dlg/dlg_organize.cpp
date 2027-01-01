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
#include <set>
#include <map>
#include <sstream>
#include <thread>


#include "base/file.h"
#include "base/format.h"
#include "base/guarded_thread.h"
#include "ui/dlg/dlg_input.h"
#include "base/gfx.h"
#include "base/json.h"
#include "base/string.h"
#include "media/anime_db.h"
#include "media/anime_item.h"
#include "media/anime_util.h"
#include "organize/anilist_catalog.h"
#include "organize/catalog.h"
#include "organize/deluge.h"
#include "organize/matcher.h"
#include "organize/operation_lock.h"
#include "organize/local_files.h"
#include "organize/path_map.h"
#include "organize/text.h"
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

Json LoadOrganizerJson();  // defined further down
void SaveOrganizerJson(Json& json);
void ApplyDelugeConfig(const Json& json);

enum Mode { kOrganize = 0, kFix = 1, kDedupe = 2, kMissing = 3, kAudit = 4, kHealth = 5 };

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
  size_t failed = 0;
  std::vector<organize::Move> applied;  // from = where it is now, to = where it was
  size_t pruned = 0;                    // empty source folders removed after the moves
};

// Runs on a worker thread. Preview only: no file is touched.
Outcome RunMode(int mode, const std::wstring& root, const std::wstring& relations_path,
                const std::wstring& cache_path) {
  Outcome out;
  organize::Options options;
  options.root = root;
  options.skip_folders = organize::Options::DefaultSkipFolders();
  ApplyOrganizerSettings(options);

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
  return out;
}

// Runs on a worker thread. Moves exactly these planned items, one at a time and in
// plan order, each logged first and never overwriting.
Outcome ExecuteItems(const std::vector<organize::PlanItem>& items, const std::wstring& root,
                     const fs::path& undo_file) {
  Outcome out;
  std::error_code ec;
  fs::create_directories(undo_file.parent_path(), ec);
  organize::UndoLog log(undo_file);
  out.undo_file = undo_file;

  std::vector<std::pair<std::wstring, std::wstring>> renamed;  // folder renames done: old, new
  std::vector<std::wstring> stuck;                             // folders that could not be renamed
  const auto under = [](const std::wstring& path, const std::wstring& dir) {
    return path.size() > dir.size() && path[dir.size()] == L'\\' && path.compare(0, dir.size(), dir) == 0;
  };

  for (const auto& item : items) {
    auto move = item.move;
    const auto planned_from = move.from.wstring();
    if (std::any_of(stuck.begin(), stuck.end(), [&](const auto& dir) { return under(planned_from, dir); })) {
      ++out.failed;
      continue;
    }
    for (const auto& [before, after] : renamed)
      if (under(move.from.wstring(), before)) move.from = after + move.from.wstring().substr(before.size());

    const auto result = organize::ApplyMoves(organize::PlanMoves({move}), log);
    if (result.moved) {
      if (item.reason == "folder") renamed.emplace_back(planned_from, move.to.wstring());
      continue;
    }
    ++out.failed;
    if (item.reason == "folder") stuck.push_back(planned_from);
    if (!result.errors.empty()) {
      if (out.error.empty()) out.error = result.errors.front();
      if (result.errors.front().find(L"nothing further moved") != std::wstring::npos) break;  // log not writable
    }
  }

  std::wstring error;
  organize::UndoLog::Load(undo_file, &out.applied, &error);
  out.pruned = organize::PruneMovedSources(root);  // the batch folders the files came out of
  return out;
}

using Links = std::vector<std::pair<int, std::wstring>>;  // anime id, linked folder

struct Relinked {
  int id;
  std::wstring before, after;  // after empty = the folder is gone, forget the link
};

// UI thread: what is linked now, for the worker to compare against.
Links LinkedFolders() {
  Links links;
  for (const auto& [id, item] : anime::db.items)
    if (const auto folder = item.GetFolder(); !folder.empty()) links.emplace_back(id, folder);
  return links;
}

// Worker thread: which anime folders were renamed or moved by these entries (or are
// gone after them). Only folders the entries concern are looked up on the share.
std::vector<Relinked> FindRelinks(const Links& links, const std::vector<organize::Move>& entries, bool reverse) {
  std::vector<Relinked> changes;
  if (links.empty() || entries.empty()) return changes;
  const auto map = MakePathMap();
  std::multimap<std::wstring, size_t> keys;
  for (size_t i = 0; i < links.size(); ++i) keys.emplace(map.Key(links[i].second), i);

  std::set<std::wstring> sources;  // folders something was moved out of, and their parents
  std::set<size_t> done;
  for (const auto& entry : entries) {
    const auto& now = reverse ? entry.to : entry.from;     // where it is after the operation
    const auto& before = reverse ? entry.from : entry.to;  // where it was
    for (auto parent = before.parent_path(); parent.has_relative_path(); parent = parent.parent_path())
      if (!sources.insert(map.Key(parent)).second) break;
    const auto range = keys.equal_range(map.Key(before));
    if (range.first == range.second) continue;  // not a linked folder
    std::error_code ec;
    if (!fs::is_directory(now, ec)) continue;
    for (auto it = range.first; it != range.second; ++it)
      if (done.insert(it->second).second)
        changes.push_back({links[it->second].first, links[it->second].second, now.wstring()});
  }
  for (const auto& [key, i] : keys) {
    if (done.count(i) || !sources.count(key)) continue;
    std::error_code ec;
    if (!fs::exists(links[i].second, ec) && !ec) changes.push_back({links[i].first, links[i].second, L""});
  }
  return changes;
}

// UI thread: points anime folders at their new place, then lists the library on a
// worker to link the folders of new shows and mark their episodes.
void Relink(const std::vector<Relinked>& changes) {
  bool changed = false;
  for (const auto& change : changes) {
    const auto item = anime::db.Find(change.id);
    if (item && item->GetFolder() == change.before) {
      item->SetFolder(change.after);
      changed = true;
    }
  }
  if (changed) taiga::settings.Save();
  ::LinkLibraryFoldersAsync();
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
  AddComboString(IDC_COMBO_ORGANIZE_MODE, L"Library health: summary from your list (instant, read only)");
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
  if (!IsWindow()) return;  // closed while a worker was running
  EnableDlgItem(IDC_BUTTON_ORGANIZE_PREVIEW, !busy);
  EnableDlgItem(IDC_BUTTON_ORGANIZE_UNDO, !busy);
  EnableDlgItem(IDC_COMBO_ORGANIZE_MODE, !busy);
  EnableDlgItem(IDC_BUTTON_ORGANIZE_APPLY, !busy && previewed_);
  EnableDlgItem(IDCANCEL, !busy);
  SetDlgItemText(IDC_STATIC_ORGANIZE_INFO, status.c_str());
}

namespace {

struct HealthShow {
  std::wstring title, folder;
  bool watching = false;
  int expected = 0;
  std::vector<int> missing;
};

// UI thread: what the program already knows (your list, the linked folders and the
// episodes the last library scan found).
std::vector<HealthShow> HealthShows() {
  std::vector<HealthShow> shows;
  for (const auto& [id, item] : anime::db.items) {
    if (!item.IsInList()) continue;
    const auto status = item.GetMyStatus();
    if (status == anime::MyStatus::Dropped) continue;
    HealthShow show;
    show.title = item.GetTitle();
    show.folder = item.GetFolder();
    show.watching = status == anime::MyStatus::Watching;
    if (!show.folder.empty() && (status == anime::MyStatus::Watching || status == anime::MyStatus::OnHold ||
                                 status == anime::MyStatus::Completed)) {
      int expected = anime::EstimateLastAiredEpisodeNumber(item);
      if (const int total = item.GetEpisodeCount(); total > 0) expected = std::min(expected, total);
      show.expected = std::max(expected, 0);
      for (int n = 1; n <= show.expected; ++n)
        if (!item.IsEpisodeAvailable(n)) show.missing.push_back(n);
    }
    shows.push_back(std::move(show));
  }
  return shows;
}

// Worker thread: checks that the linked folders are there and writes the overview.
std::vector<std::wstring> HealthLines(const std::vector<HealthShow>& shows, int review_count, bool review_open) {
  std::vector<std::wstring> lines, unlinked, incomplete;
  int linked = 0, missing_total = 0, bad_folder = 0;
  for (const auto& show : shows) {
    if (show.folder.empty()) {
      if (show.watching) unlinked.push_back(show.title);
      continue;
    }
    ++linked;
    std::error_code ec;
    if (!fs::is_directory(show.folder, ec)) { ++bad_folder; continue; }
    if (show.missing.empty()) continue;
    missing_total += static_cast<int>(show.missing.size());
    incomplete.push_back(show.title + L": missing " + organize::FormatEpisodeRanges(show.missing) + L" (of " + std::to_wstring(show.expected) + L")");
  }
  lines.push_back(L"Your list: " + std::to_wstring(shows.size()) + L" entries (without Dropped); " + std::to_wstring(linked) + L" have a folder linked.");
  lines.push_back(std::to_wstring(incomplete.size()) + L" show(s) with missing episodes (" + std::to_wstring(missing_total) +
                  L" episodes), " + std::to_wstring(unlinked.size()) + L" Watching show(s) without a folder, " +
                  std::to_wstring(bad_folder) + L" linked folder(s) that cannot be found.");
  if (review_open || review_count > 0)
    lines.push_back(L"Review page: " + std::to_wstring(review_count) + L" open item(s) from the last scan.");
  lines.push_back(L"(Episodes are those found by the last library scan; use Scan library on the Review page to refresh.)");
  if (!incomplete.empty()) {
    lines.push_back(L"");
    lines.push_back(L"Missing episodes:");
    std::sort(incomplete.begin(), incomplete.end());
    for (const auto& line : incomplete) lines.push_back(L"  " + line);
  }
  if (!unlinked.empty()) {
    lines.push_back(L"");
    lines.push_back(L"Watching, no folder linked:");
    std::sort(unlinked.begin(), unlinked.end());
    for (const auto& title : unlinked) lines.push_back(L"  " + title);
  }
  return lines;
}

}  // namespace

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
  if (mode == kHealth) {
    SetBusy(true, L"Checking the linked folders...");
    const auto shows = HealthShows();
    const int review_count = DlgReview.GetOpenCount();
    const bool review_open = DlgReview.IsWindow() != FALSE;
    base::GuardedThread(
        [this, shows, review_count, review_open]() {
          auto plan = std::make_shared<organize::Plan>();
          plan->log = HealthLines(shows, review_count, review_open);
          PostToUi([this, plan]() {
            ShowItems(*plan);
            SetBusy(false, L"Library health ready. Nothing is changed by reports.");
          });
        },
        [this](const std::string& what) {
          PostToUi([this, what]() {
            SetBusy(false, L"Library health stopped: " + StrToWstr(what));
          });
        }).detach();
    return;
  }
  SetBusy(true, L"Working out the plan (matching names against AniList can take a while)...");
  SetTask(L"organize", L"Organize: previewing...");

  const std::wstring root = folders.front();
  const std::wstring relations = taiga::GetPath(taiga::Path::DatabaseAnimeRelations);
  const std::wstring cache = DataFile(L"anilist_cache.json");
  base::GuardedThread([this, mode, root, relations, cache]() {
    auto outcome = std::make_shared<Outcome>(RunMode(mode, root, relations, cache));
    PostToUi([this, mode, outcome]() {
      EndTask(L"organize");
      previewed_items_ = outcome->plan.items;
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
  }, [this](const std::string& what) {
    PostToUi([this, what]() {
      EndTask(L"organize");
      const auto text = L"Preview stopped: " + StrToWstr(what);
      SetBusy(false, text);
      ChangeStatusText(text);
    });
  }).detach();
}

// Removes the torrents of files that were just moved from Deluge (files stay), if the person asked for it.
void RemoveMovedFromDeluge(const std::vector<organize::Move>& applied) {
  if (applied.empty() || !organize::DelugeEnabled() || !LoadOrganizerJson().value("deluge_remove_moved", false)) return;
  std::vector<fs::path> originals;
  for (const auto& entry : applied) originals.push_back(entry.to);  // `to` = where the file was before
  base::GuardedThread([originals]() {
    std::wstring error;
    const int removed = organize::DelugeRemoveFinishedFor(originals, &error);
    PostToUi([removed, error]() {
      if (!error.empty()) ChangeStatusText(L"Deluge: could not remove finished torrents ({})"_format(error));
      else if (removed) ChangeStatusText(L"Removed {} finished torrent(s) from Deluge (files kept)."_format(removed));
    });
  }, [](const std::string& what) {
    PostToUi([what]() { ChangeStatusText(L"Deluge: could not remove finished torrents ({})"_format(StrToWstr(what))); });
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

  auto token = organize::OperationToken::TryAcquire(L"Organize");
  if (!token) {
    SetDlgItemText(IDC_STATIC_ORGANIZE_INFO, (L"Another operation is running (" + organize::OperationToken::Holder() + L"). Try again when it is done.").c_str());
    return;
  }
  previewed_ = false;
  SetBusy(true, L"Applying...");
  SetTask(L"organize", L"Organize: applying...");
  const std::wstring root = folders.front();
  const std::wstring relations = taiga::GetPath(taiga::Path::DatabaseAnimeRelations);
  const std::wstring cache = DataFile(L"anilist_cache.json");
  const auto stamp = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  const fs::path undo_file = fs::path(DataFile(L"undo")) / (std::wstring(name) + L"-" + std::to_wstring(stamp) + L".json");
  const auto links = LinkedFolders();
  const auto previewed = previewed_items_;
  base::GuardedThread([this, mode, root, relations, cache, undo_file, links, previewed, token = std::move(token)]() mutable {
    // Plan again (things may have changed since the preview), but move only what was shown
    const auto key = [](const organize::PlanItem& item) { return item.move.from.wstring() + L"|" + item.move.to.wstring(); };
    std::set<std::wstring> shown;
    for (const auto& item : previewed) shown.insert(key(item));
    const auto fresh = RunMode(mode, root, relations, cache);
    std::vector<organize::PlanItem> items;
    for (const auto& item : fresh.plan.items)
      if (shown.count(key(item))) items.push_back(item);
    const size_t unseen = fresh.plan.items.size() - items.size();
    const size_t dropped = previewed.size() > items.size() ? previewed.size() - items.size() : 0;

    auto outcome = std::make_shared<Outcome>(ExecuteItems(items, root, undo_file));
    const auto relinks = FindRelinks(links, outcome->applied, false);
    PostToUi([this, outcome, relinks, unseen, dropped]() {
      EndTask(L"organize");
      const auto moved = outcome->applied.size();
      if (moved) Relink(relinks);
      RemoveMovedFromDeluge(outcome->applied);
      std::wstring text = L"Done: {} move(s)."_format(moved);
      if (outcome->pruned) text += L" Removed {} empty folder(s)."_format(outcome->pruned);
      if (moved) text += L" Undo log: " + outcome->undo_file.filename().wstring();
      if (outcome->failed) text += L" {} not moved."_format(outcome->failed);
      if (!outcome->error.empty()) text += L" (" + outcome->error + L")";
      if (dropped) text += L" {} previewed change(s) no longer apply."_format(dropped);
      if (unseen) text += L" {} new change(s) were not in the preview and were left; Preview again to see them."_format(unseen);
      SetBusy(false, text);
      list_.DeleteAllItems();
      if (moved && DlgReview.IsWindow()) DlgReview.StartScan();
    });
  }, [this, undo_file](const std::string& what) {
    PostToUi([this, what, undo_file]() {
      EndTask(L"organize");
      const auto text = L"Apply stopped: {}. Any moves made are in the undo log {}."_format(
          StrToWstr(what), undo_file.filename().wstring());
      SetBusy(false, text);
      ChangeStatusText(text);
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

void SaveOrganizerJson(Json& json) {
  const auto password = json.value("deluge_password", std::string());
  if (!password.empty() && password.rfind("dpapi:", 0) != 0)  // saved by an older version as plain text
    json["deluge_password"] = organize::ProtectSecret(password);
  SaveToFile(json.dump(1), DataFile(L"organizer.json"));
}

void ApplyDelugeConfig(const Json& json) {
  organize::DelugeConfig config;
  config.url = json.value("deluge_url", std::string());
  config.password = organize::UnprotectSecret(json.value("deluge_password", std::string()));
  config.hold_seeding = json.value("deluge_hold_seeding", false);
  config.allow_untrusted_cert = json.value("deluge_allow_untrusted_cert", false);
  organize::SetDeluge(config);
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
  // Files still being downloaded are left alone (0 minutes turns this off)
  organize::SetDownloadGuard(std::max(0, json.value("download_idle_minutes", 5)) * 60);
  // Empty folders left behind by a move (a torrent's own folder, say) are removed afterwards
  organize::SetPruneEmptyFolders(json.value("prune_empty_folders", true));
  // Torrents Deluge reports as unfinished are left alone too (empty address = off)
  ApplyDelugeConfig(json);
  // Torrents are sent to Deluge with a download folder inside this path (empty = use the watch folder)
  organize::SetDelugeLibraryPath(json.value("deluge_library_path", std::string()));
  if (const auto groups = ListSetting(json, "preferred_groups"); !groups.empty())
    options.preferred_groups = groups;
  for (const auto& folder : ListSetting(json, "skip_folders")) options.skip_folders.insert(folder);
}

// Release-group order for duplicates, folders to skip, auto-organize interval.
void OrganizeDialog::Settings() {
  enum : UINT { kGroups = 1, kSkip = 2, kInterval = 3, kIdle = 4, kDeluge = 5, kAutoSubs = 6, kDelugeSend = 7, kHoldSeeding = 8, kRemoveMoved = 9 };
  HMENU menu = ::CreatePopupMenu();
  ::AppendMenu(menu, MF_STRING, kGroups, L"Preferred release groups for duplicates...");
  ::AppendMenu(menu, MF_STRING, kSkip, L"Folders to skip...");
  ::AppendMenu(menu, MF_STRING, kInterval, L"Auto-organize interval...");
  ::AppendMenu(menu, MF_STRING, kIdle, L"Wait after a download changes...");
  ::AppendMenu(menu, MF_STRING, kDeluge, L"Deluge connection...");
  ::AppendMenu(menu, MF_STRING | (LoadOrganizerJson().value("deluge_hold_seeding", false) ? MF_CHECKED : 0), kHoldSeeding,
               L"Leave files of torrents still in Deluge (seeding) alone");
  ::AppendMenu(menu, MF_STRING | (LoadOrganizerJson().value("deluge_remove_moved", false) ? MF_CHECKED : 0), kRemoveMoved,
               L"Remove finished torrents from Deluge after their files are filed");
  ::AppendMenu(menu, MF_STRING, kDelugeSend, L"Send torrents to Deluge (library path on the NAS)...");
  ::AppendMenu(menu, MF_STRING | (LoadOrganizerJson().value("auto_subs", false) ? MF_CHECKED : 0), kAutoSubs,
               L"Fetch Japanese subtitles for auto-organized files");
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
  } else if (choice == kRemoveMoved) {
    json["deluge_remove_moved"] = !json.value("deluge_remove_moved", false);
    SaveOrganizerJson(json);
    SetDlgItemText(IDC_STATIC_ORGANIZE_INFO,
                   json["deluge_remove_moved"].get<bool>()
                       ? L"After a run, the finished torrents whose files were filed are removed from Deluge. The files stay on disk."
                       : L"Torrents stay in Deluge after their files are filed.");
    return;
  } else if (choice == kHoldSeeding) {
    json["deluge_hold_seeding"] = !json.value("deluge_hold_seeding", false);
    SaveOrganizerJson(json);
    ApplyDelugeConfig(json);
    SetDlgItemText(IDC_STATIC_ORGANIZE_INFO,
                   json["deluge_hold_seeding"].get<bool>()
                       ? L"Files of every torrent that is still in Deluge are left where they are (until you remove the torrent there)."
                       : L"Only torrents that are not finished are left alone.");
    return;
  } else if (choice == kDelugeSend) {
    std::string suggestion = json.value("deluge_library_path", std::string());
    std::wstring problem;
    const auto folders = taiga::settings.GetLibraryFolders();
    if (suggestion.empty() && !folders.empty() && organize::DelugeEnabled()) {
      const HCURSOR previous = ::SetCursor(::LoadCursor(nullptr, IDC_WAIT));
      suggestion = organize::DelugeSuggestLibraryPath(folders.front(), &problem);
      if (suggestion.empty()) suggestion = organize::DelugeDefaultDownloadFolder();
      ::SetCursor(previous);
    }
    dlg.title = L"Send torrents to Deluge";
    dlg.info = L"The folder on the NAS (as Deluge sees it, e.g. /mnt/pool/tank/anime) that is your first library folder. "
               L"Torrents are then sent to Deluge directly and saved in the show's folder there. Leave empty to keep using the watch folder:";
    dlg.text = StrToWstr(suggestion);
    dlg.Show(GetWindowHandle());
    if (dlg.result != IDOK) return;
    std::wstring path = dlg.text;
    Trim(path);
    json["deluge_library_path"] = WstrToStr(path);
    SaveOrganizerJson(json);
    organize::SetDelugeLibraryPath(WstrToStr(path));
    SetDlgItemText(IDC_STATIC_ORGANIZE_INFO,
                   path.empty() ? L"Torrents go to the watch folder as before."
                                : (organize::DelugeEnabled() ? L"Saved. Downloaded torrents are now sent to Deluge."
                                                              : L"Saved, but the Deluge connection is not set up yet (Deluge connection...)."));
    return;
  } else if (choice == kAutoSubs) {
    json["auto_subs"] = !json.value("auto_subs", false);
    SaveOrganizerJson(json);
    SetDlgItemText(IDC_STATIC_ORGANIZE_INFO,
                   json["auto_subs"].get<bool>()
                       ? L"After each automatic run, Hato fetches Japanese subtitles for the new videos (needs the jimaku.cc key saved once via Fetch JA subs...)."
                       : L"Automatic runs no longer fetch subtitles.");
    return;
  } else if (choice == kDeluge) {
    dlg.title = L"Deluge WebUI";
    dlg.info = L"Address of the Deluge WebUI, e.g. http://192.168.1.10:8112. Files of torrents that are not finished are left alone. Leave empty to turn this off:";
    dlg.text = StrToWstr(json.value("deluge_url", std::string()));
    dlg.Show(GetWindowHandle());
    if (dlg.result != IDOK) return;
    std::wstring address = dlg.text;
    Trim(address);
    json["deluge_url"] = WstrToStr(address);
    if (!address.empty()) {
      if (address.find(L"://") == std::wstring::npos) json["deluge_url"] = "http://" + WstrToStr(address);
      InputDialog pass;
      pass.title = L"Deluge WebUI password";
      pass.info = L"The WebUI password (Deluge's default is \"deluge\"). It is stored in anontokyo's data folder on this PC:";
      pass.SetPassword(true);
      pass.Show(GetWindowHandle());
      if (pass.result != IDOK) return;
      json["deluge_password"] = organize::ProtectSecret(WstrToStr(pass.text));
    } else {
      json["deluge_password"] = "";
    }
    SaveOrganizerJson(json);
    ApplyDelugeConfig(json);
    if (!organize::DelugeEnabled()) {
      SetDlgItemText(IDC_STATIC_ORGANIZE_INFO, L"Deluge check is off.");
      return;
    }
    SetDlgItemText(IDC_STATIC_ORGANIZE_INFO, L"Saved. Testing the connection to Deluge...");
    const HCURSOR previous = ::SetCursor(::LoadCursor(nullptr, IDC_WAIT));
    const auto status = organize::RefreshDeluge();
    ::SetCursor(previous);
    SetDlgItemText(IDC_STATIC_ORGANIZE_INFO,
                   status.ok ? (L"Connected to Deluge: " + std::to_wstring(status.unfinished) + L" unfinished torrent(s), " +
                                std::to_wstring(status.files) + L" file(s) held back.").c_str()
                             : (L"Could not use Deluge: " + status.error).c_str());
    return;
  } else if (choice == kIdle) {
    dlg.title = L"Files being downloaded";
    dlg.info = L"A video is left alone while it changed less than this many minutes ago, has a download control file next to it (.aria2, .part, .!qB) or is open in another program. 0 turns this off:";
    dlg.SetNumbers(true, 0, 240, json.value("download_idle_minutes", 5));
    dlg.Show(GetWindowHandle());
    if (dlg.result != IDOK) return;
    json["download_idle_minutes"] = std::max(0, _wtoi(dlg.text.c_str()));
  } else {
    dlg.title = L"Auto-organize interval";
    dlg.info = L"Minutes between checks for new files (while anontokyo is running):";
    dlg.SetNumbers(true, 5, 1440, json.value("auto_minutes", 15));
    dlg.Show(GetWindowHandle());
    if (dlg.result != IDOK) return;
    json["auto_minutes"] = std::max(5, _wtoi(dlg.text.c_str()));
  }
  SaveOrganizerJson(json);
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

  auto token = organize::OperationToken::TryAcquire(L"Organize undo");
  if (!token) {
    SetDlgItemText(IDC_STATIC_ORGANIZE_INFO, (L"Another operation is running (" + organize::OperationToken::Holder() + L"). Try again when it is done.").c_str());
    return;
  }
  previewed_ = false;
  SetBusy(true, L"Undoing...");
  SetTask(L"organize", L"Organize: undoing...");
  const auto links = LinkedFolders();
  base::GuardedThread([this, log_file, links, token = std::move(token)]() mutable {
    std::vector<organize::Move> entries;
    std::wstring error;
    organize::UndoLog::Load(log_file, &entries, &error);
    auto result = std::make_shared<organize::UndoResult>(organize::UndoMoves(log_file));
    const auto relinks = FindRelinks(links, entries, true);
    PostToUi([this, relinks, result]() {
      EndTask(L"organize");
      if (result->restored) Relink(relinks);
      std::wstring text = L"Restored {} file(s), left {} alone."_format(result->restored, result->skipped);
      if (!result->messages.empty()) text += L" " + result->messages.front();
      SetBusy(false, text);
      list_.DeleteAllItems();
      if (DlgReview.IsWindow()) DlgReview.StartScan();
    });
  }, [this](const std::string& what) {
    PostToUi([this, what]() {
      EndTask(L"organize");
      const auto text = L"Undo stopped: " + StrToWstr(what);
      SetBusy(false, text);
      ChangeStatusText(text);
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
  auto token = organize::OperationToken::TryAcquire(L"Auto-organize");
  if (!token) {  // something else is moving files: try again next time
    auto_running = false;
    return;
  }
  const auto links = LinkedFolders();
  base::GuardedThread([root, relations, cache, links, token = std::move(token)]() mutable {
    std::error_code ec;
    if (!fs::exists(root, ec)) {  // share not connected
      auto_running = false;
      return;
    }
    const auto preview = RunMode(kOrganize, root, relations, cache);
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
    // exactly the items just checked against the cap
    auto outcome = std::make_shared<Outcome>(ExecuteItems(preview.plan.items, root, undo_file));
    const auto relinks = FindRelinks(links, outcome->applied, false);
    PostToUi([outcome, relinks]() {
      const auto moved = outcome->applied.size();
      if (moved) Relink(relinks);  // also links folders of new shows, marks episodes available
      RemoveMovedFromDeluge(outcome->applied);
      if (moved && LoadOrganizerJson().value("auto_subs", false)) {
        // New videos only (subtitle files that came along are skipped); nothing is asked, nothing popped up
        std::vector<std::wstring> videos;
        for (const auto& entry : outcome->applied)
          if (organize::IsVideoExt(organize::SplitExt(entry.from.filename().wstring()).second))
            videos.push_back(entry.from.wstring());
        if (!videos.empty()) ui::FetchJapaneseSubtitles(videos, nullptr, {}, true);
      }
      if (moved) {
        ChangeStatusText(L"Auto-organize: filed {} new file(s). Undo log: {}"_format(moved, outcome->undo_file.filename().wstring()));
        if (DlgReview.IsWindow()) DlgReview.StartScan();
      } else if (!outcome->error.empty()) {
        ChangeStatusText(L"Auto-organize: " + outcome->error);
      }
      auto_running = false;
    });
  }, [](const std::string& what) {
    auto_running = false;
    PostToUi([what]() { ChangeStatusText(L"Auto-organize stopped: " + StrToWstr(what)); });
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
  base::GuardedThread([]() {
    std::this_thread::sleep_for(std::chrono::minutes(2));
    for (;;) {
      PostToUi([]() { RunAutoOnce(); });
      std::this_thread::sleep_for(std::chrono::minutes(std::max(5, LoadOrganizerJson().value("auto_minutes", 15))));
    }
  }, [](const std::string& what) {
    auto_started = false;
    PostToUi([what]() { ChangeStatusText(L"Auto-organize timer stopped: " + StrToWstr(what)); });
  }).detach();
}

}  // namespace ui
