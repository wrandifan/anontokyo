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

#include "ui/dlg/dlg_review.h"
#include "ui/dlg/dlg_organize.h"
#include "ui/dlg/dlg_input.h"
#include "ui/tasks.h"

#include <algorithm>
#include <filesystem>
#include <chrono>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <atomic>
#include <map>
#include <thread>

#include "base/file.h"
#include "base/gfx.h"
#include "base/format.h"
#include "base/guarded_thread.h"
#include "base/json.h"
#include "base/string.h"
#include "organize/anilist_catalog.h"
#include "organize/catalog.h"
#include "organize/matcher.h"
#include "organize/internal.h"
#include "organize/local_files.h"
#include "organize/mover.h"
#include "organize/operation_lock.h"
#include "organize/parse.h"
#include "organize/relations.h"
#include "organize/text.h"
#include "taiga/path.h"
#include "taiga/resource.h"
#include "taiga/settings.h"
#include "ui/dlg/dlg_main.h"
#include "ui/hato.h"
#include "ui/theme.h"
#include "ui/ui.h"

constexpr unsigned int WM_TAIGA_REVIEWSCAN = WM_USER + 1339;
constexpr UINT_PTR kScanTimer = 1;

namespace ui {

ReviewDialog DlgReview;

namespace {

}  // namespace

// Shared between the scan thread and the page's timer.
struct ScanProgress {
  std::atomic<int> stage{0};  // 1 matching new files, 2 checking subtitles, 3 saving
  std::atomic<size_t> files{0};
  std::atomic<size_t> shows_done{0};
  std::atomic<size_t> shows_total{0};
};

namespace {

struct ScanResult {
  std::vector<organize::Finding> findings;
  std::map<std::wstring, bool> japanese;
  std::wstring summary;
};

std::wstring DataFile(const wchar_t* name) {
  return taiga::GetPath(taiga::Path::Data) + name;
}

// Remembers whether a video has Japanese subtitles, keyed by path, size and
// modification time, so only new or changed files are opened over the network.
class SubtitleCache {
public:
  void Load(const std::wstring& file) {
    file_ = file;
    std::string content;
    Json json;
    if (!ReadFromFile(file, content) || !JsonParseString(content, json) || !json.is_object())
      return;
    for (auto it = json.begin(); it != json.end(); ++it) {
      const auto& v = it.value();
      if (v.is_array() && v.size() == 3)
        entries_[StrToWstr(it.key())] = {v[0].get<uint64_t>(), v[1].get<int64_t>(), v[2].get<bool>()};
    }
  }

  void Save() const {
    std::lock_guard lock(mutex_);
    Json json = Json::object();
    for (const auto& [path, e] : entries_)
      json[WstrToStr(path)] = Json::array({e.size, e.mtime, e.japanese});
    SaveToFile(json.dump(0), file_);
  }

  // Japanese subtitles = a Japanese track inside the video (cached, only changes
  // with the file) or a Japanese subtitle file next to it (looked at every scan,
  // so files added later, e.g. by Hato, are noticed). `folder_subtitles` are the
  // subtitle file names of the video's folder, if the caller already listed them.
  bool HasJapanese(const std::wstring& path, const std::vector<std::wstring>* folder_subtitles = nullptr) {
    namespace fs = std::filesystem;
    const auto video_name = fs::path(path).filename().wstring();
    const auto stem = organize::SplitExt(video_name).first;
    organize::LocalFile external;
    const auto consider = [&](const std::wstring& name) {
      if (organize::IsSubtitleExt(organize::SplitExt(name).second) && name.size() > stem.size() &&
          _wcsnicmp(name.c_str(), stem.c_str(), stem.size()) == 0 && name[stem.size()] == L'.')
        external.subtitles.push_back(name.substr(stem.size() + 1));
    };
    if (folder_subtitles) {
      for (const auto& name : *folder_subtitles) consider(name);
    } else {
      std::error_code ec;
      for (const auto& entry : fs::directory_iterator(fs::path(path).parent_path(), ec))
        consider(entry.path().filename().wstring());
    }
    if (organize::HasJapaneseSubtitles(external))
      return true;
    return HasJapaneseTrack(path);
  }

  bool HasJapaneseTrack(const std::wstring& path) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const uint64_t size = fs::file_size(path, ec);
    const int64_t mtime = ec ? 0 : fs::last_write_time(path, ec).time_since_epoch().count();
    {
      std::lock_guard lock(mutex_);
      const auto it = entries_.find(path);
      if (it != entries_.end() && it->second.size == size && it->second.mtime == mtime)
        return it->second.japanese;
    }
    auto file = organize::DescribeLocalFile(path);
    file.subtitles.clear();  // only the container's own tracks are cached
    const bool japanese = organize::HasJapaneseSubtitles(file);
    std::lock_guard lock(mutex_);
    entries_[path] = {size, mtime, japanese};
    return japanese;
  }

private:
  struct Entry { uint64_t size; int64_t mtime; bool japanese; };
  std::wstring file_;
  mutable std::mutex mutex_;
  std::map<std::wstring, Entry> entries_;
};

// Runs on a worker thread: previews organize + dedupe (no file is touched) and
// collects what needs a decision. Match results are cached for the next run.
ScanResult RunScan(const std::wstring& root, const std::wstring& relations_path,
                   const std::wstring& cache_path, const std::wstring& subtitle_cache_path,
                   const std::shared_ptr<ScanProgress>& progress) {
  ScanResult result;
  progress->stage = 1;

  organize::Options options;
  options.root = root;
  options.skip_folders = organize::Options::DefaultSkipFolders();
  ApplyOrganizerSettings(options);

  organize::MatchCache cache;
  cache.Load(cache_path);
  organize::AniListCatalog catalog;
  organize::Matcher matcher(catalog, cache);
  const auto relations = organize::Relations::Load(relations_path);

  const auto organize_plan = organize::PlanOrganize(options, matcher, relations);
  const auto dedupe_plan = organize::PlanDedupe(options);
  const auto subtitle_plan = organize::CheckSubtitles(options);
  cache.Save(cache_path);

  result.findings = organize_plan.findings;
  result.findings.insert(result.findings.end(), dedupe_plan.findings.begin(),
                         dedupe_plan.findings.end());
  result.findings.insert(result.findings.end(), subtitle_plan.findings.begin(),
                         subtitle_plan.findings.end());

  // Japanese subtitles: which video files lack them (what Hato should fetch from
  // jimaku.cc) and which copies of a duplicate have them. Probed on a few threads.
  SubtitleCache subtitles;
  subtitles.Load(subtitle_cache_path);
  const auto shows = organize::detail::ListShows(root);
  progress->shows_total = shows.size();
  progress->stage = 2;
  std::vector<std::vector<organize::Finding>> per_show(shows.size());
  std::atomic<size_t> next{0};
  const auto work = [&]() {
    for (size_t i; (i = next++) < shows.size();) {
      std::vector<std::wstring> missing;
      size_t total = 0;
      const auto listing = organize::detail::ListDir(shows[i].path);
      std::vector<std::wstring> folder_subtitles;
      for (const auto& entry : listing) {
        const auto n = entry.path().filename().wstring();
        if (organize::IsSubtitleExt(organize::SplitExt(n).second)) folder_subtitles.push_back(n);
      }
      for (const auto& entry : listing) {
        std::error_code ec;
        const auto name = entry.path().filename().wstring();
        if (!entry.is_regular_file(ec) || !organize::IsVideoExt(organize::SplitExt(name).second) ||
            organize::IsExtra(name))
          continue;
        ++total;
        if (!subtitles.HasJapanese(entry.path().wstring(), &folder_subtitles))
          missing.push_back(name);
        ++progress->files;
      }
      ++progress->shows_done;
      if (!missing.empty()) {
        std::sort(missing.begin(), missing.end());
        per_show[i].push_back({"no-japanese-subs", shows[i].path.wstring(),
                               L"{} of {} episode(s) have no Japanese subtitles"_format(missing.size(), total),
                               missing});
      }
    }
  };
  std::vector<std::thread> threads;
  std::mutex error_mutex;
  std::string error;
  for (int t = 0; t < 4; ++t)
    threads.push_back(base::GuardedThread(work, [&](const std::string& what) {
      std::lock_guard lock(error_mutex);
      error = what;
    }));
  for (auto& t : threads) t.join();
  if (!error.empty()) throw std::runtime_error(error);  // handled by the scan thread
  size_t no_japanese = 0;
  for (auto& list : per_show)
    for (auto& f : list) {
      no_japanese += f.details.size();
      result.findings.push_back(std::move(f));
    }

  for (const auto& finding : result.findings) {
    if (finding.kind.rfind("duplicate", 0) != 0)
      continue;
    for (const auto& name : finding.details) {
      const auto path = (std::filesystem::path(finding.path) / name).wstring();
      if (!result.japanese.count(path))
        result.japanese[path] = subtitles.HasJapanese(path);
    }
  }
  progress->stage = 3;
  subtitles.Save();

  size_t moves = 0;
  for (const auto& item : organize_plan.items)
    if (item.reason != "unknown")
      ++moves;
  result.summary = L"Scanned {}: {} file(s) ready to organize, {} duplicate(s) to move aside, {} to review ({} orphan subtitle file(s)); {} video(s) without Japanese subtitles{}"_format(
      root, moves, dedupe_plan.items.size(), result.findings.size(), subtitle_plan.findings.size(), no_japanese,
      relations.size() == 0 ? L". (anime-relations data not found: later seasons may be mismatched)" : L".");
  return result;
}

}  // namespace

BOOL ReviewDialog::OnInitDialog() {
  list_.Attach(GetDlgItem(IDC_LIST_REVIEW));
  list_.SetExtendedStyle(LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT | LVS_EX_INFOTIP |
                         LVS_EX_LABELTIP);
  list_.SetTheme();
  list_.InsertColumn(0, ScaleX(150), ScaleX(60), LVCFMT_LEFT, L"Kind");
  list_.InsertColumn(1, ScaleX(330), ScaleX(100), LVCFMT_LEFT, L"File or folder");
  list_.InsertColumn(2, ScaleX(260), ScaleX(100), LVCFMT_LEFT, L"Why");
  list_.InsertColumn(3, ScaleX(300), ScaleX(100), LVCFMT_LEFT, L"Candidates / details");

  RebuildKindFilter();

  SetDlgItemText(IDC_STATIC_REVIEW_STATUS,
                 L"Press \"Scan library\" to look for files that need a decision.");
  LoadDismissed();
  if (LoadResults())
    RefreshList();
  return TRUE;
}

INT_PTR ReviewDialog::DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
  switch (uMsg) {
    case WM_MOUSEWHEEL:
      return list_.SendMessage(uMsg, wParam, lParam);
    case WM_TIMER:
      if (wParam == kScanTimer) {
        UpdateProgress();
        return TRUE;
      }
      break;
    case WM_TAIGA_REVIEWSCAN:
      FinishScan(reinterpret_cast<void*>(lParam));
      return TRUE;
  }

  return DialogProcDefault(hwnd, uMsg, wParam, lParam);
}

BOOL ReviewDialog::OnCommand(WPARAM wParam, LPARAM lParam) {
  switch (LOWORD(wParam)) {
    case IDC_BUTTON_REVIEW_SCAN:
      StartScan();
      return TRUE;

    case IDC_COMBO_REVIEW_FILTER:
      if (HIWORD(wParam) == CBN_SELCHANGE)
        RefreshList(false);
      return TRUE;

    case IDC_BUTTON_REVIEW_KEEP:
      KeepOne();
      return TRUE;

    case IDC_BUTTON_REVIEW_FETCH:
      FetchSubtitles();
      return TRUE;

    case IDC_BUTTON_REVIEW_MATCH:
      Decide();
      return TRUE;

    case IDC_BUTTON_REVIEW_ORGANIZE:
      DlgOrganize.Show(GetWindowHandle());
      return TRUE;

    case IDC_BUTTON_REVIEW_SELECTALL:
      SelectAllRows();
      return TRUE;

    case IDC_BUTTON_REVIEW_OPEN: {
      const int index = SelectedFinding();
      if (index >= 0)
        OpenFolderAndSelectFile(findings_[index].path);
      return TRUE;
    }

    case IDC_BUTTON_REVIEW_DISMISS: {
      // Dismiss every selected row; they stay hidden after the next scan
      bool any = false;
      for (int row = list_.GetNextItem(-1, LVNI_SELECTED); row >= 0;
           row = list_.GetNextItem(row, LVNI_SELECTED)) {
        if (row < static_cast<int>(shown_.size())) {
          dismissed_.insert(KeyOf(findings_[shown_[row]]));
          any = true;
        }
      }
      if (any) {
        SaveDismissed();
        RefreshList();
      }
      return TRUE;
    }
  }

  return FALSE;
}

void ReviewDialog::SelectAllRows() {
  ::SetFocus(list_.GetWindowHandle());
  ListView_SetItemState(list_.GetWindowHandle(), -1, LVIS_SELECTED, LVIS_SELECTED);
}

LRESULT ReviewDialog::OnNotify(int idCtrl, LPNMHDR pnmh) {
  // Ctrl+A selects every row
  if (pnmh->hwndFrom == list_.GetWindowHandle() && pnmh->code == LVN_KEYDOWN) {
    const auto* key = reinterpret_cast<NMLVKEYDOWN*>(pnmh);
    if (key->wVKey == 'A' && (::GetKeyState(VK_CONTROL) & 0x8000))
      SelectAllRows();
  }
  if (pnmh->hwndFrom == list_.GetWindowHandle() && pnmh->code == NM_DBLCLK) {
    const int index = SelectedFinding();
    if (index >= 0)
      OpenFolderAndSelectFile(findings_[index].path);
  }
  return 0;
}

void ReviewDialog::OnSize(UINT uMsg, UINT nType, SIZE size) {
  if (uMsg != WM_SIZE)
    return;

  ShowDlgItem(IDC_PROGRESS_REVIEW, scanning_ ? SW_SHOW : SW_HIDE);
  const int margin = ScaleX(4);
  const int button_height = ScaleY(24);
  int x = margin;
  const struct {
    int id;
    int width;
  } buttons[] = {{IDC_BUTTON_REVIEW_SCAN, 100}, {IDC_BUTTON_REVIEW_ORGANIZE, 95}, {IDC_BUTTON_REVIEW_MATCH, 80}, {IDC_BUTTON_REVIEW_KEEP, 90}, {IDC_BUTTON_REVIEW_FETCH, 110},
                 {IDC_BUTTON_REVIEW_OPEN, 90}, {IDC_BUTTON_REVIEW_SELECTALL, 75},
                 {IDC_BUTTON_REVIEW_DISMISS, 70}};
  for (const auto& b : buttons) {
    ::SetWindowPos(GetDlgItem(b.id), nullptr, x, margin, ScaleX(b.width), button_height,
                   SWP_NOZORDER);
    x += ScaleX(b.width) + margin;
  }
  ::SetWindowPos(GetDlgItem(IDC_COMBO_REVIEW_FILTER), nullptr, x, margin, ScaleX(170), ScaleY(200),
                 SWP_NOZORDER);
  x += ScaleX(170) + margin;
  ::SetWindowPos(GetDlgItem(IDC_PROGRESS_REVIEW), nullptr, x, margin + ScaleY(6), ScaleX(110), ScaleY(12),
                 SWP_NOZORDER);
  x += ScaleX(110) + margin;
  ::SetWindowPos(GetDlgItem(IDC_STATIC_REVIEW_STATUS), nullptr, x + margin, margin + ScaleY(5),
                 std::max<int>(0, size.cx - x - 2 * margin), button_height, SWP_NOZORDER);

  const int top = button_height + 2 * margin;
  win::Rect rect(0, top, size.cx, size.cy);
  list_.SetPosition(nullptr, rect, 0);
}

////////////////////////////////////////////////////////////////////////////////

std::wstring ReviewDialog::KeyOf(const organize::Finding& finding) {
  return StrToWstr(finding.kind) + L"|" + finding.path;
}

int ReviewDialog::SelectedFinding() const {
  const int row = const_cast<win::ListView&>(list_).GetNextItem(-1, LVNI_SELECTED);
  return (row >= 0 && row < static_cast<int>(shown_.size())) ? shown_[row] : -1;
}

int ReviewDialog::GetOpenCount() const {
  int count = 0;
  for (const auto& finding : findings_)
    if (!dismissed_.count(KeyOf(finding)))
      ++count;
  return count;
}

bool ReviewDialog::LoadDismissed() {
  dismissed_.clear();
  dismissed_loaded_ = true;

  std::string content;
  if (!ReadFromFile(DataFile(L"review.json"), content))
    return false;

  Json json;
  if (!JsonParseString(content, json) || !json.is_object())
    return false;
  for (const auto& entry : json["dismissed"])
    if (entry.is_string())
      dismissed_.insert(StrToWstr(entry.get<std::string>()));
  return true;
}

void ReviewDialog::SaveDismissed() const {
  Json json;
  json["dismissed"] = Json::array();
  for (const auto& key : dismissed_)
    json["dismissed"].push_back(WstrToStr(key));
  SaveToFile(json.dump(1), DataFile(L"review.json"));
}

// Fills the "kind of issue" drop-down from the findings that are still open,
// with a count per kind, and keeps the current choice when it still exists.
void ReviewDialog::RebuildKindFilter() {
  const int old_index = static_cast<int>(GetComboSelection(IDC_COMBO_REVIEW_FILTER));
  const std::string old_kind =
      old_index > 0 && old_index <= static_cast<int>(filter_kinds_.size()) ? filter_kinds_[old_index - 1] : "";

  std::map<std::string, int> counts;
  int total = 0;
  for (const auto& finding : findings_) {
    if (dismissed_.count(KeyOf(finding))) continue;
    ++counts[finding.kind];
    ++total;
  }

  SendDlgItemMessage(IDC_COMBO_REVIEW_FILTER, CB_RESETCONTENT, 0, 0);
  filter_kinds_.clear();
  AddComboString(IDC_COMBO_REVIEW_FILTER, (L"All issues (" + ToWstr(total) + L")").c_str());
  int select = 0;
  for (const auto& [kind, count] : counts) {
    filter_kinds_.push_back(kind);
    if (kind == old_kind) select = static_cast<int>(filter_kinds_.size());
    AddComboString(IDC_COMBO_REVIEW_FILTER, (StrToWstr(kind) + L" (" + ToWstr(count) + L")").c_str());
  }
  SetComboSelection(IDC_COMBO_REVIEW_FILTER, select);
}

std::wstring ReviewDialog::DetailsText(const organize::Finding& finding) const {
  std::vector<std::wstring> parts;
  for (const auto& detail : finding.details) {
    if (finding.kind.rfind("duplicate", 0) == 0) {
      const auto it = japanese_.find((std::filesystem::path(finding.path) / detail).wstring());
      parts.push_back(detail + (it == japanese_.end() ? L"" : it->second ? L"  [JA subs]" : L"  [no JA subs]"));
    } else {
      parts.push_back(detail);
    }
  }
  return Join(parts, L"  |  ");
}

// For a file with no confident AniList match: choose one of the candidates (or
// enter an AniList id), or put the title in Unknown. The decision is remembered in
// the match cache, so the next Organize run files it accordingly. "Skip" is Dismiss.
void ReviewDialog::Decide() {
  const int index = SelectedFinding();
  if (index < 0 || (findings_[index].kind != "low-match" && findings_[index].kind != "no-match")) {
    SetDlgItemText(IDC_STATIC_REVIEW_STATUS, L"Select a low-match or no-match row first.");
    return;
  }
  const auto finding = findings_[index];
  // The title the matcher looked up is quoted in the reason
  const auto first = finding.reason.find(L'\''), last = finding.reason.rfind(L'\'');
  if (first == std::wstring::npos || last <= first) return;
  const std::wstring title = finding.reason.substr(first + 1, last - first - 1);

  std::vector<int> ids;
  for (const auto& detail : finding.details) {
    const auto at = detail.rfind(L"[AniList ");
    ids.push_back(at == std::wstring::npos ? 0 : _wtoi(detail.c_str() + at + 9));
  }

  enum : UINT { kUnknown = 1, kById = 2, kBase = 10 };
  HMENU menu = ::CreatePopupMenu();
  ::AppendMenu(menu, MF_STRING | MF_GRAYED, 0, (L"Which show is \"" + title + L"\"?").c_str());
  for (size_t i = 0; i < finding.details.size(); ++i) {
    std::wstring label = finding.details[i].substr(0, 110);
    for (size_t pos = 0; (pos = label.find(L'&', pos)) != std::wstring::npos; pos += 2) label.insert(pos, 1, L'&');
    ::AppendMenu(menu, MF_STRING | (ids[i] ? 0 : MF_GRAYED), kBase + static_cast<UINT>(i), label.c_str());
  }
  ::AppendMenu(menu, MF_SEPARATOR, 0, nullptr);
  ::AppendMenu(menu, MF_STRING, kById, L"Enter an AniList id...");
  ::AppendMenu(menu, MF_STRING, kUnknown, L"Put in Unknown");
  POINT cursor;
  ::GetCursorPos(&cursor);
  ::SetForegroundWindow(GetWindowHandle());
  const UINT choice = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, cursor.x, cursor.y, 0,
                                       GetWindowHandle(), nullptr);
  ::DestroyMenu(menu);
  if (choice == 0) return;

  int id = 0;
  bool unknown = choice == kUnknown;
  if (choice == kById) {
    InputDialog dlg;
    dlg.title = L"AniList id";
    dlg.info = L"AniList id of the show (the number at the end of its anilist.co/anime/ link):";
    dlg.SetNumbers(true, 1, 99999999, 1);
    dlg.Show(GetWindowHandle());
    if (dlg.result != IDOK) return;
    id = _wtoi(dlg.text.c_str());
    if (id <= 0) return;
  } else if (choice >= kBase) {
    id = ids[choice - kBase];
  }

  SetDlgItemText(IDC_STATIC_REVIEW_STATUS, L"Saving your decision...");
  const auto cache_path = DataFile(L"anilist_cache.json");
  const auto key = KeyOf(finding);
  base::GuardedThread([this, title, id, unknown, cache_path, key]() {
    organize::AniListCatalog catalog;
    std::optional<organize::Media> media;
    std::wstring error;
    if (!unknown) {
      media = catalog.ById(id);  // the slow part, before the cache is opened
      if (!media) error = L"Could not look up AniList id {}."_format(id);
    }
    if (error.empty()) {
      static std::mutex cache_mutex;  // two decisions in a row must not overwrite each other
      std::lock_guard lock(cache_mutex);
      organize::MatchCache cache;
      cache.Load(cache_path);
      organize::Matcher matcher(catalog, cache);
      if (unknown)
        matcher.DecideUnknown(title);
      else
        matcher.DecideMatch(title, *media);
      cache.Save(cache_path);
    }
    ui::PostToUi([this, error, key, unknown, title]() {
      if (!error.empty()) {
        SetDlgItemText(IDC_STATIC_REVIEW_STATUS, error.c_str());
        return;
      }
      for (size_t i = 0; i < findings_.size(); ++i)
        if (KeyOf(findings_[i]) == key) {
          findings_.erase(findings_.begin() + i);
          break;
        }
      SaveResults();
      RefreshList();
      const std::wstring message =
          (unknown ? L"Remembered: \"" + title + L"\" goes to Unknown." : L"Remembered the match for \"" + title + L"\".") +
          L" Run Organize to file it.";
      SetDlgItemText(IDC_STATIC_REVIEW_STATUS, message.c_str());
    });
  }, [this](const std::string& what) {
    ui::PostToUi([this, what]() {
      const auto message = L"Could not save your decision: " + StrToWstr(what);
      SetDlgItemText(IDC_STATIC_REVIEW_STATUS, message.c_str());
      ui::ChangeStatusText(message);
    });
  }).detach();
}

// Lets the user pick which copy of a duplicate episode stays. The others (and
// the subtitle files that share their name) move to <show>\Duplicates\, with
// an undo log in data\undo.
// Several duplicate rows selected: pick one rule (a release group, the largest file, or the copy
// with Japanese subtitles) and apply it to every selected row at once, with a single confirmation
// and a single undo log. Rows the rule does not decide are left in the list.
static bool IsKeepable(const organize::Finding& f) { return f.kind == "duplicate-unresolved" || f.kind == "duplicate"; }

// One folder can have several duplicate rows, so kind and path alone do not name a row
static bool SameFinding(const organize::Finding& a, const organize::Finding& b) {
  return a.kind == b.kind && a.path == b.path && a.reason == b.reason && a.details == b.details;
}

// Worker thread: what is really there for each selected row (the share can be slow).
static std::vector<ReviewDialog::CopySet> InspectCopies(const std::vector<organize::Finding>& findings) {
  namespace fs = std::filesystem;
  std::map<std::wstring, std::vector<std::wstring>> subtitles;  // folder -> subtitle file names
  std::vector<ReviewDialog::CopySet> sets;
  for (const auto& finding : findings) {
    const fs::path folder = finding.path;
    if (!subtitles.count(finding.path)) {
      auto& names = subtitles[finding.path];
      std::error_code ec;
      for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        const auto name = it->path().filename().wstring();
        if (organize::IsSubtitleExt(organize::SplitExt(name).second)) names.push_back(name);
      }
    }
    ReviewDialog::CopySet set;
    set.finding = finding;
    for (const auto& name : finding.details) {
      std::error_code ec;
      if (!fs::is_regular_file(folder / name, ec)) continue;
      ReviewDialog::Copy copy;
      copy.name = name;
      const auto size = fs::file_size(folder / name, ec);
      copy.size = ec ? 0 : size;
      const auto stem = organize::SplitExt(name).first;
      copy.related.push_back(name);
      for (const auto& other : subtitles[finding.path])
        if (organize::VideoStem(other) == stem) copy.related.push_back(other);
      set.copies.push_back(std::move(copy));
    }
    sets.push_back(std::move(set));
  }
  return sets;
}

// Everything that goes aside: the other copies plus subtitles with their stem
static std::vector<organize::Move> MovesAside(const ReviewDialog::CopySet& set, const std::wstring& keep) {
  const std::filesystem::path folder = set.finding.path;
  std::vector<organize::Move> moves;
  for (const auto& copy : set.copies) {
    if (copy.name == keep) continue;
    for (const auto& file : copy.related)
      moves.push_back({folder / file, folder / L"Duplicates" / file});
  }
  return moves;
}

void ReviewDialog::KeepOne() {
  std::vector<organize::Finding> picked;
  for (int row = list_.GetNextItem(-1, LVNI_SELECTED); row >= 0; row = list_.GetNextItem(row, LVNI_SELECTED))
    if (row < static_cast<int>(shown_.size()) && IsKeepable(findings_[shown_[row]]))
      picked.push_back(findings_[shown_[row]]);
  const bool many = picked.size() > 1;
  if (!many) {
    const int index = SelectedFinding();
    if (index < 0 || !IsKeepable(findings_[index])) {
      SetDlgItemText(IDC_STATIC_REVIEW_STATUS, L"Select a duplicate row first.");
      return;
    }
    picked = {findings_[index]};
  }
  if (working_) return;
  working_ = true;
  SetDlgItemText(IDC_STATIC_REVIEW_STATUS, L"Looking at the copies...");
  base::GuardedThread([this, picked, many]() {
    auto sets = InspectCopies(picked);
    ui::PostToUi([this, many, sets = std::move(sets)]() {
      working_ = false;
      if (!::IsWindowVisible(GetWindowHandle())) return;  // the user left the page
      SetDlgItemText(IDC_STATIC_REVIEW_STATUS, L"");
      if (many)
        ChooseMany(sets);
      else
        ChooseOne(sets.front());
    });
  }, [this](const std::string& what) {
    ui::PostToUi([this, what]() {
      working_ = false;
      const auto message = L"Could not look at the copies: " + StrToWstr(what);
      SetDlgItemText(IDC_STATIC_REVIEW_STATUS, message.c_str());
      ui::ChangeStatusText(message);
    });
  }).detach();
}

void ReviewDialog::ChooseMany(const std::vector<CopySet>& sets) {
  namespace fs = std::filesystem;
  const auto lower = [](std::wstring s) { for (auto& ch : s) ch = static_cast<wchar_t>(::towlower(ch)); return s; };
  const auto group_of = [&](const std::wstring& name) { return lower(organize::ParseRaw(name).group); };

  std::map<std::wstring, std::wstring> groups;  // lowercase -> as written
  for (const auto& set : sets)
    for (const auto& name : set.finding.details) {
      const auto g = group_of(name);
      if (!g.empty()) groups.emplace(g, organize::ParseRaw(name).group);
    }

  std::vector<std::wstring> group_keys;
  HMENU menu = ::CreatePopupMenu();
  ::AppendMenu(menu, MF_STRING | MF_GRAYED, 0, (L"Keep, for the " + ToWstr(static_cast<int>(sets.size())) + L" selected rows:").c_str());
  for (const auto& [key, shown] : groups) {
    group_keys.push_back(key);
    std::wstring label = L"The [" + shown + L"] copy";
    for (size_t pos = 0; (pos = label.find(L'&', pos)) != std::wstring::npos; pos += 2) label.insert(pos, 1, L'&');
    ::AppendMenu(menu, MF_STRING, 10 + group_keys.size() - 1, label.c_str());
  }
  ::AppendMenu(menu, MF_SEPARATOR, 0, nullptr);
  ::AppendMenu(menu, MF_STRING, 1, L"The largest file");
  ::AppendMenu(menu, MF_STRING, 2, L"The copy with Japanese subtitles (else the largest)");
  RECT rect;
  ::GetWindowRect(GetDlgItem(IDC_BUTTON_REVIEW_KEEP), &rect);
  const int choice = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, rect.left, rect.bottom, 0,
                                      GetWindowHandle(), nullptr);
  ::DestroyMenu(menu);
  if (choice < 1) return;

  std::vector<Decision> decisions;
  size_t file_count = 0;
  int undecided = 0;
  for (const auto& set : sets) {
    const fs::path folder = set.finding.path;
    if (set.copies.size() < 2) { ++undecided; continue; }
    const auto has_ja = [&](const std::wstring& n) { const auto it = japanese_.find((folder / n).wstring()); return it != japanese_.end() && it->second; };
    std::vector<const Copy*> candidates;
    for (const auto& copy : set.copies) candidates.push_back(&copy);
    if (choice >= 10) {
      const auto& want = group_keys[choice - 10];
      candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [&](const Copy* n) { return group_of(n->name) != want; }), candidates.end());
    } else if (choice == 2) {
      const bool any = std::any_of(candidates.begin(), candidates.end(), [&](const Copy* n) { return has_ja(n->name); });
      if (any) candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [&](const Copy* n) { return !has_ja(n->name); }), candidates.end());
    }
    if (candidates.empty()) { ++undecided; continue; }
    const auto best = *std::max_element(candidates.begin(), candidates.end(), [](const Copy* a, const Copy* b) { return a->size < b->size; });
    decisions.push_back({set.finding, best->name, MovesAside(set, best->name)});
    file_count += decisions.back().moves.size();
  }
  if (decisions.empty()) {
    SetDlgItemText(IDC_STATIC_REVIEW_STATUS, L"That rule does not decide any of the selected rows.");
    return;
  }
  std::wstring question = L"Apply this rule to " + ToWstr(static_cast<int>(decisions.size())) + L" episode(s)?\n" +
                          ToWstr(static_cast<int>(file_count)) + L" file(s) move to each show's Duplicates\\ folder (undo log written).";
  if (undecided) question += L"\n" + ToWstr(undecided) + L" row(s) stay in the list (rule does not apply).";
  question += L"\n\nFirst few:\n";
  for (size_t k = 0; k < decisions.size() && k < 6; ++k) question += L"keep  " + decisions[k].keep + L"\n";
  if (::MessageBox(GetWindowHandle(), question.c_str(), L"Keep one copy of each", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return;

  ApplyKeep(std::move(decisions));
}

// Moves the losing copies aside on a worker thread, logged in one undo file.
void ReviewDialog::ApplyKeep(std::vector<Decision> decisions) {
  namespace fs = std::filesystem;
  if (working_) return;
  auto token = organize::OperationToken::TryAcquire(L"Review");
  if (!token) {
    SetDlgItemText(IDC_STATIC_REVIEW_STATUS, (L"Another operation is running (" + organize::OperationToken::Holder() + L"). Try again when it is done.").c_str());
    return;
  }
  working_ = true;
  SetDlgItemText(IDC_STATIC_REVIEW_STATUS, L"Moving the other copies aside...");
  const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
  const fs::path undo_dir = fs::path(taiga::GetPath(taiga::Path::Data)) / L"undo";
  const fs::path log_file = undo_dir / (L"review-" + std::to_wstring(stamp) + L".json");

  base::GuardedThread([this, decisions = std::move(decisions), undo_dir, log_file, token = std::move(token)]() mutable {
    std::error_code ec;
    fs::create_directories(undo_dir, ec);
    organize::UndoLog log(log_file);
    organize::ApplyResult total;
    std::vector<organize::Finding> done;
    for (const auto& d : decisions) {
      // never move the others aside when the copy to keep is gone
      if (!fs::is_regular_file(fs::path(d.finding.path) / d.keep, ec)) {
        total.skipped += d.moves.size();
        total.errors.push_back(d.keep + L" is no longer there");
        continue;
      }
      const auto result = organize::ApplyMoves(organize::PlanMoves(d.moves), log);
      total.moved += result.moved;
      total.skipped += result.skipped;
      total.failed += result.failed;
      total.errors.insert(total.errors.end(), result.errors.begin(), result.errors.end());
      if (result.moved > 0) done.push_back(d.finding);
    }
    const std::wstring what = decisions.size() == 1 ? L"Kept " + decisions.front().keep + L"; moved " : L"Moved ";
    std::wstring status = what + ToWstr(static_cast<int>(total.moved)) + L" file(s) to Duplicates";
    if (decisions.size() > 1) status += L" for " + ToWstr(static_cast<int>(done.size())) + L" episode(s)";
    status += L".";
    if (total.failed || total.skipped)
      status += L" " + ToWstr(static_cast<int>(total.failed + total.skipped)) + L" not moved (" +
                (total.errors.empty() ? L"destination exists" : total.errors.front()) + L").";
    status += L" Undo log: " + log_file.filename().wstring();
    ui::PostToUi([this, status, done = std::move(done)]() {
      working_ = false;
      if (!done.empty()) {
        findings_.erase(std::remove_if(findings_.begin(), findings_.end(), [&](const organize::Finding& f) {
          return std::any_of(done.begin(), done.end(), [&](const organize::Finding& d) { return SameFinding(f, d); });
        }), findings_.end());
        SaveResults();
        RefreshList();
      }
      SetDlgItemText(IDC_STATIC_REVIEW_STATUS, status.c_str());
    });
  }, [this, log_file](const std::string& what) {
    ui::PostToUi([this, what, log_file]() {
      working_ = false;
      const auto message = L"Moving stopped: " + StrToWstr(what) + L". Any moves made are in the undo log " +
                           log_file.filename().wstring();
      SetDlgItemText(IDC_STATIC_REVIEW_STATUS, message.c_str());
      ui::ChangeStatusText(message);
    });
  }).detach();
}

// Settings > Advanced > Cache > "Review results": forgets the current list and everything that was
// dismissed, so the next scan shows it all again. Files, match decisions (Match...) and undo logs
// are not touched. Works whether or not the Review page has been opened yet.
void ReviewDialog::ClearAll() {
  if (scanning_) return;
  findings_.clear();
  shown_.clear();
  dismissed_.clear();
  dismissed_loaded_ = true;
  japanese_.clear();
  summary_.clear();
  SaveDismissed();
  SaveResults();
  if (IsWindow()) {
    RefreshList();
    SetDlgItemText(IDC_STATIC_REVIEW_STATUS, L"Review cleared. Press Scan library to look again.");
  }
  UpdateCounter();
}

void ReviewDialog::ChooseOne(const CopySet& set) {
  if (set.copies.size() < 2) {
    SetDlgItemText(IDC_STATIC_REVIEW_STATUS, L"The copies are no longer there. Scan again.");
    return;
  }
  const std::filesystem::path folder = set.finding.path;

  // Pick the file to keep
  HMENU menu = ::CreatePopupMenu();
  ::AppendMenu(menu, MF_STRING | MF_GRAYED, 0, L"Keep this one:");
  for (size_t i = 0; i < set.copies.size(); ++i) {
    const auto& copy = set.copies[i];
    const auto it = japanese_.find((folder / copy.name).wstring());
    std::wstring label = copy.name;
    for (size_t pos = 0; (pos = label.find(L'&', pos)) != std::wstring::npos; pos += 2)
      label.insert(pos, 1, L'&');
    label += L"   (" + ToSizeString(copy.size);
    if (it != japanese_.end()) label += it->second ? L", JA subs" : L", no JA subs";
    label += L")";
    ::AppendMenu(menu, MF_STRING, 1 + i, label.c_str());
  }
  RECT rect;
  ::GetWindowRect(GetDlgItem(IDC_BUTTON_REVIEW_KEEP), &rect);
  const int choice = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, rect.left,
                                      rect.bottom, 0, GetWindowHandle(), nullptr);
  ::DestroyMenu(menu);
  if (choice < 1)
    return;
  const auto keep = set.copies[choice - 1].name;
  auto moves = MovesAside(set, keep);

  std::wstring question = L"Keep:\n" + keep + L"\n\nMove aside to Duplicates\\:\n";
  for (const auto& move : moves)
    question += move.from.filename().wstring() + L"\n";
  if (::MessageBox(GetWindowHandle(), question.c_str(), L"Keep one copy", MB_OKCANCEL | MB_ICONQUESTION) != IDOK)
    return;

  ApplyKeep({{set.finding, keep, std::move(moves)}});
}

// Fetches Japanese subtitles (Hato) for the selected "no Japanese subtitles" rows,
// or for every such row in the list when none is selected.
void ReviewDialog::FetchSubtitles() {
  std::vector<int> rows;
  for (int row = list_.GetNextItem(-1, LVNI_SELECTED); row >= 0; row = list_.GetNextItem(row, LVNI_SELECTED))
    rows.push_back(row);
  if (rows.empty())
    for (int row = 0; row < static_cast<int>(shown_.size()); ++row)
      rows.push_back(row);

  std::vector<std::wstring> videos;
  for (const int row : rows) {
    if (row >= static_cast<int>(shown_.size())) continue;
    const auto& finding = findings_[shown_[row]];
    if (finding.kind != "no-japanese-subs") continue;
    for (const auto& name : finding.details)
      videos.push_back((std::filesystem::path(finding.path) / name).wstring());
  }
  if (videos.empty()) {
    SetDlgItemText(IDC_STATIC_REVIEW_STATUS,
                   L"Nothing to fetch: select \"no-japanese-subs\" rows (or filter by that kind).");
    return;
  }

  ui::FetchJapaneseSubtitles(videos, [this]() {
    SetDlgItemText(IDC_STATIC_REVIEW_STATUS, L"Hato finished. Scanning again to update the list...");
    StartScan();
  });
}

void ReviewDialog::UpdateCounter() {
  const int open = GetOpenCount();
  std::wstring text = L"Review";
  if (open > 0)
    text += L" (" + ToWstr(open) + L")";
  DlgMain.treeview.SetItem(DlgMain.treeview.hti.at(kSidebarItemReview), text.c_str());
}

void ReviewDialog::RefreshList(bool rebuild_filter) {
  if (rebuild_filter)
    RebuildKindFilter();
  list_.DeleteAllItems();
  shown_.clear();
  const int filter = static_cast<int>(GetComboSelection(IDC_COMBO_REVIEW_FILTER));
  const std::string kind_filter =
      filter > 0 && filter <= static_cast<int>(filter_kinds_.size()) ? filter_kinds_[filter - 1] : "";

  for (size_t i = 0; i < findings_.size(); ++i) {
    const auto& finding = findings_[i];
    if (dismissed_.count(KeyOf(finding)))
      continue;
    if (!kind_filter.empty() && finding.kind != kind_filter)
      continue;
    const int row = list_.InsertItem(static_cast<int>(shown_.size()), -1, -1, 0, nullptr,
                                     StrToWstr(finding.kind).c_str(), static_cast<LPARAM>(i));
    list_.SetItem(row, 1, finding.path.c_str());
    list_.SetItem(row, 2, finding.reason.c_str());
    list_.SetItem(row, 3, DetailsText(finding).c_str());
    shown_.push_back(static_cast<int>(i));
  }
  UpdateCounter();
}

void ReviewDialog::StartScan() {
  if (scanning_)
    return;

  const auto folders = taiga::settings.GetLibraryFolders();
  if (folders.empty()) {
    SetDlgItemText(IDC_STATIC_REVIEW_STATUS,
                   L"No library folder is set. Add one under Settings > Library > Folders.");
    return;
  }

  scanning_ = true;
  EnableDlgItem(IDC_BUTTON_REVIEW_SCAN, FALSE);
  SetDlgItemText(IDC_STATIC_REVIEW_STATUS,
                 L"Scanning (matching new files against AniList; this can take a while)...");

  const HWND hwnd = GetWindowHandle();
  const std::wstring root = folders.front();
  const std::wstring relations = taiga::GetPath(taiga::Path::DatabaseAnimeRelations);
  const std::wstring cache = DataFile(L"anilist_cache.json");
  const std::wstring subtitle_cache = DataFile(L"subtitle_cache2.json");

  progress_ = std::make_shared<ScanProgress>();
  const auto progress = progress_;
  ShowDlgItem(IDC_PROGRESS_REVIEW, SW_SHOW);
  SendDlgItemMessage(IDC_PROGRESS_REVIEW, PBM_SETMARQUEE, TRUE, 30);
  ::SetTimer(GetWindowHandle(), kScanTimer, 250, nullptr);

  base::GuardedThread([hwnd, root, relations, cache, subtitle_cache, progress]() {
    auto* result = new ScanResult(RunScan(root, relations, cache, subtitle_cache, progress));
    if (!::PostMessage(hwnd, WM_TAIGA_REVIEWSCAN, 0, reinterpret_cast<LPARAM>(result)))
      delete result;
  }, [this](const std::string& what) {
    ui::PostToUi([this, what]() {
      scanning_ = false;
      ::KillTimer(GetWindowHandle(), kScanTimer);
      ShowDlgItem(IDC_PROGRESS_REVIEW, SW_HIDE);
      EnableDlgItem(IDC_BUTTON_REVIEW_SCAN, TRUE);
      EndTask(L"review");
      const auto message = L"Review scan stopped: " + StrToWstr(what);
      SetDlgItemText(IDC_STATIC_REVIEW_STATUS, message.c_str());
      ui::ChangeStatusText(message);
    });
  }).detach();
}

void ReviewDialog::UpdateProgress() {
  if (!progress_ || !scanning_)
    return;
  const HWND bar = GetDlgItem(IDC_PROGRESS_REVIEW);
  std::wstring text;
  switch (progress_->stage) {
    case 1:
      text = L"Step 1/2: matching new files and looking for duplicates (can take a while)...";
      break;
    case 2: {
      const auto done = progress_->shows_done.load(), total = progress_->shows_total.load();
      LONG_PTR style = ::GetWindowLongPtr(bar, GWL_STYLE);
      if (style & PBS_MARQUEE) {
        SendDlgItemMessage(IDC_PROGRESS_REVIEW, PBM_SETMARQUEE, FALSE, 0);
        ::SetWindowLongPtr(bar, GWL_STYLE, style & ~PBS_MARQUEE);
      }
      SendDlgItemMessage(IDC_PROGRESS_REVIEW, PBM_SETRANGE32, 0, static_cast<LPARAM>(std::max<size_t>(total, 1)));
      SendDlgItemMessage(IDC_PROGRESS_REVIEW, PBM_SETPOS, static_cast<WPARAM>(done), 0);
      text = L"Step 2/2: checking subtitles: " + ToWstr(static_cast<int>(progress_->files.load())) +
             L" files, " + ToWstr(static_cast<int>(done)) + L" / " + ToWstr(static_cast<int>(total)) + L" shows";
      break;
    }
    default:
      text = L"Saving...";
  }
  SetDlgItemText(IDC_STATIC_REVIEW_STATUS, text.c_str());
  if (progress_->stage == 2)
    SetTask(L"review", L"Review scan: " + text.substr(text.find(L':') + 2), progress_->shows_done.load(), progress_->shows_total.load());
  else
    SetTask(L"review", L"Review scan: " + text);
}

void ReviewDialog::FinishScan(void* data) {
  std::unique_ptr<ScanResult> result(static_cast<ScanResult*>(data));
  scanning_ = false;
  ::KillTimer(GetWindowHandle(), kScanTimer);
  ShowDlgItem(IDC_PROGRESS_REVIEW, SW_HIDE);
  EnableDlgItem(IDC_BUTTON_REVIEW_SCAN, TRUE);
  EndTask(L"review");

  findings_ = std::move(result->findings);
  japanese_ = std::move(result->japanese);
  summary_ = result->summary;
  SaveResults();
  RefreshList();
  SetDlgItemText(IDC_STATIC_REVIEW_STATUS, result->summary.c_str());
}

// The last scan is kept on disk and shown again at the next start; only
// "Scan library" replaces it.
void ReviewDialog::SaveResults() const {
  Json json = Json::object();
  json["summary"] = WstrToStr(summary_);
  json["findings"] = Json::array();
  for (const auto& f : findings_) {
    Json item = Json::object();
    item["kind"] = f.kind;
    item["path"] = WstrToStr(f.path);
    item["reason"] = WstrToStr(f.reason);
    item["details"] = Json::array();
    for (const auto& d : f.details) item["details"].push_back(WstrToStr(d));
    json["findings"].push_back(item);
  }
  json["japanese"] = Json::object();
  for (const auto& [path, has] : japanese_) json["japanese"][WstrToStr(path)] = has;
  SaveToFile(json.dump(0), DataFile(L"review_results.json"));
}

bool ReviewDialog::LoadResults() {
  std::string content;
  Json json;
  if (!ReadFromFile(DataFile(L"review_results.json"), content) || !JsonParseString(content, json) ||
      !json.is_object() || !json.contains("findings") || !json["findings"].is_array())
    return false;
  findings_.clear();
  japanese_.clear();
  for (const auto& item : json["findings"]) {
    organize::Finding f;
    f.kind = item.value("kind", "");
    f.path = StrToWstr(item.value("path", ""));
    f.reason = StrToWstr(item.value("reason", ""));
    if (item.contains("details") && item["details"].is_array())
      for (const auto& d : item["details"])
        if (d.is_string()) f.details.push_back(StrToWstr(d.get<std::string>()));
    findings_.push_back(std::move(f));
  }
  if (json.contains("japanese") && json["japanese"].is_object())
    for (auto it = json["japanese"].begin(); it != json["japanese"].end(); ++it)
      if (it.value().is_boolean()) japanese_[StrToWstr(it.key())] = it.value().get<bool>();
  summary_ = StrToWstr(json.value("summary", ""));
  SetDlgItemText(IDC_STATIC_REVIEW_STATUS, (L"Last scan (press Scan library to refresh): " + summary_).c_str());
  return true;
}

}  // namespace ui
