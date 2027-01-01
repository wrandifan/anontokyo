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

#include "track/scanner.h"

#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <utility>

#include "base/file.h"
#include "base/guarded_thread.h"
#include "base/log.h"
#include "base/string.h"
#include "media/anime_db.h"
#include "media/anime_util.h"
#include "organize/text.h"
#include "taiga/settings.h"
#include "track/episode_util.h"
#include "track/recognition.h"
#include "ui/dlg/dlg_main.h"
#include "ui/hato.h"
#include "ui/ui.h"

namespace {

// Folders the organizer sets files aside in: no show is ever linked to one, or below one.
bool IsSetAsideName(const std::wstring& name) {
  return IsEqual(name, L"Unknown") || IsEqual(name, L"Duplicates") || IsEqual(name, L"Originals");
}

// Only the part below the library folder counts.
bool IsSetAside(const std::wstring& root, const std::wstring& name) {
  std::wstring path = AddTrailingSlash(root) + name;
  for (const auto& library : taiga::settings.GetLibraryFolders()) {
    const auto prefix = AddTrailingSlash(library);
    if (path.size() > prefix.size() && IsEqual(path.substr(0, prefix.size()), prefix)) {
      path.erase(0, prefix.size());
      break;
    }
  }
  size_t begin = 0;
  while (begin < path.size()) {
    size_t end = path.find_first_of(L"\\/", begin);
    if (end == std::wstring::npos) end = path.size();
    if (IsSetAsideName(path.substr(begin, end - begin)))
      return true;
    begin = end + 1;
  }
  return false;
}

}  // namespace

namespace track {

void Scanner::BuildFolderIndex() {
  folder_index_.clear();
  std::unordered_map<std::wstring, int> seen;  // name -> count, to drop ambiguous names
  for (const auto& [id, item] : anime::db.items) {
    const auto title = item.GetTitle();
    if (title.empty())
      continue;
    const auto name = ToLower_Copy(organize::FolderName(title));
    if (name.empty())
      continue;
    ++seen[name];
    folder_index_[name] = id;
  }
  for (const auto& [name, count] : seen) {
    if (count > 1)
      folder_index_.erase(name);  // two shows share this name (long titles cut at the same word)
  }
}

int Scanner::LinkFolders(const std::vector<std::pair<std::wstring, std::wstring>>& folders) {
  BuildFolderIndex();
  int linked = 0;
  for (const auto& [root, name] : folders) {
    const auto it = folder_index_.find(ToLower_Copy(name));
    if (it == folder_index_.end() || IsSetAside(root, name))
      continue;
    const auto item = anime::db.Find(it->second);
    if (item && item->GetFolder().empty()) {
      item->SetFolder(AddTrailingSlash(root) + name);
      ++linked;
    }
  }
  if (linked > 0)
    taiga::settings.Save();
  return linked;
}

bool Scanner::OnDirectory(const base::FileSearchResult& result) {
  if (IsSetAside(result.root, result.name))
    return false;

  // A folder named the way the organizer names show folders belongs to that show
  if (const auto it = folder_index_.find(ToLower_Copy(result.name)); it != folder_index_.end()) {
    if (const auto indexed = anime::db.Find(it->second)) {
      if (indexed->GetFolder().empty())
        indexed->SetFolder(AddTrailingSlash(result.root) + result.name);
      if (anime_id_ && anime_id_.value() == indexed->GetId()) {
        path_found_ = AddTrailingSlash(result.root) + result.name;
        if (options.skip_files)
          return true;
      }
      return false;
    }
  }

  static track::recognition::ParseOptions parse_options;
  parse_options.parse_path = false;
  parse_options.streaming_media = false;

  if (!Meow.Parse(result.name, parse_options, episode_)) {
    LOGD(L"Could not parse directory: {}", result.name);
    return false;
  }

  static track::recognition::MatchOptions match_options;
  match_options.allow_sequels = false;
  match_options.check_airing_date = false;
  match_options.check_anime_type = false;
  match_options.check_episode_number = false;
  match_options.streaming_media = false;

  Meow.Identify(episode_, false, match_options);

  const auto anime_item = anime::db.Find(episode_.anime_id);

  if (anime_item && Meow.IsValidAnimeType(episode_)) {
    if (anime_item->GetFolder().empty())
      anime_item->SetFolder(AddTrailingSlash(result.root) + result.name);

    if (anime_id_ && anime_id_.value() == anime_item->GetId()) {
      path_found_ = AddTrailingSlash(result.root) + result.name;
      if (options.skip_files)
        return true;
    }
  }

  return false;
}

bool Scanner::OnFile(const base::FileSearchResult& result) {
  const auto path = AddTrailingSlash(result.root) + result.name;

  static track::recognition::ParseOptions parse_options;
  parse_options.parse_path = true;
  parse_options.streaming_media = false;

  if (!Meow.Parse(path, parse_options, episode_)) {
    LOGD(L"Could not parse filename: {}", result.name);
    return false;
  }

  static track::recognition::MatchOptions match_options;
  match_options.allow_sequels = true;
  match_options.check_airing_date = true;
  match_options.check_anime_type = true;
  match_options.check_episode_number = true;
  match_options.streaming_media = false;

  Meow.Identify(episode_, false, match_options);

  const auto anime_item = anime::db.Find(episode_.anime_id);

  if (anime_item && Meow.IsValidAnimeType(episode_) &&
      Meow.IsValidFileExtension(episode_)) {
    const int upper_bound = anime::GetEpisodeHigh(episode_);
    const int lower_bound = anime::GetEpisodeLow(episode_);

    if (!anime::IsValidEpisodeNumber(upper_bound,
                                     anime_item->GetEpisodeCount()) ||
        !anime::IsValidEpisodeNumber(lower_bound,
                                     anime_item->GetEpisodeCount())) {
      const auto episode_number = anime::GetEpisodeRange(episode_);
      LOGD(L"Invalid episode number: {}\nFile: {}", episode_number, path);
      return false;
    }

    for (int i = lower_bound; i <= upper_bound; ++i) {
      anime_item->SetEpisodeAvailability(i, true, path);
    }

    if (anime_id_ && anime_id_.value() == anime_item->GetId()) {
      // Check if we've found the episode we were looking for
      if (episode_number_ > 0 && episode_number_ >= lower_bound &&
          episode_number_ <= upper_bound) {
        path_found_ = path;
        return true;
      }
      // Check if all episodes are available
      if (episode_number_ == 0 && IsAllEpisodesAvailable(*anime_item)) {
        return true;
      }
    }
  }

  return false;
}

bool Scanner::Search(const std::wstring& root) {
  if (!options.skip_directories)
    BuildFolderIndex();
  return base::FileSearch::Search(root,
      [this](const base::FileSearchResult& result) {
        return OnDirectory(result);
      },
      [this](const base::FileSearchResult& result) {
        return OnFile(result);
      }
  );
}

bool Scanner::Replay(const std::vector<base::FileSearchResult>& files) {
  for (const auto& result : files) {
    if (OnFile(result))
      return true;
  }
  return false;
}

const std::wstring& Scanner::path_found() const {
  return path_found_;
}

void Scanner::set_anime_id(int anime_id) {
  if (anime::IsValidId(anime_id)) {
    anime_id_ = anime_id;
  } else {
    anime_id_.reset();
  }
}

void Scanner::set_episode_number(int episode_number) {
  episode_number_ = episode_number;
}

void Scanner::set_path_found(const std::wstring& path_found) {
  path_found_ = path_found;
}

}  // namespace track

////////////////////////////////////////////////////////////////////////////////

void ScanAvailableEpisodes(bool silent) {
  for (auto& [id, item] : anime::db.items) {
    anime::ValidateFolder(item);
  }

  ScanAvailableEpisodes(silent, anime::ID_UNKNOWN, 0);
}

void ScanAvailableEpisodes(bool silent, int anime_id, int episode_number) {
  using track::scanner;

  const auto library_folders = taiga::settings.GetLibraryFolders();

  // Check if any library folder is available
  if (!silent && library_folders.empty()) {
    ui::OnSettingsLibraryFoldersEmpty();
    return;
  }

  if (!silent) {
    ui::taskbar_list.SetProgressState(TBPF_INDETERMINATE);
    ui::SetSharedCursor(IDC_WAIT);
    ui::ChangeStatusText(L"Scanning available episodes...");
  }

  scanner.set_anime_id(anime_id);
  scanner.set_episode_number(episode_number);
  // Casting file size threshold to int shouldn't be a problem, as the value
  // is never supposed to exceed INT_MAX (i.e. ~2GB).
  scanner.options.min_file_size =
      taiga::settings.GetLibraryFileSizeThreshold();
  scanner.set_path_found(L"");

  auto anime_item = anime::db.Find(anime_id);
  bool found = false;

  if (anime_item) {
    // Check if the anime folder still exists
    anime::ValidateFolder(*anime_item);

    // Search the anime folder for available episodes
    if (!anime_item->GetFolder().empty()) {
      scanner.options.skip_directories = true;
      scanner.options.skip_files = false;
      scanner.options.skip_subdirectories = false;
      found = scanner.Search(anime_item->GetFolder());
    }

    // Search the cached episode path
    if (!found && !anime_item->GetNextEpisodePath().empty()) {
      const auto next_episode_path =
          GetPathOnly(anime_item->GetNextEpisodePath());
      if (!IsEqual(next_episode_path, anime_item->GetFolder())) {
        scanner.options.skip_directories = true;
        scanner.options.skip_files = false;
        scanner.options.skip_subdirectories = true;
        found = scanner.Search(next_episode_path);
      }
    }
  }

  if (!found) {
    // Search library folders for available episodes
    for (const auto& folder : library_folders) {
      if (!FolderExists(folder))
        continue;  // Might be a disconnected external drive
      bool skip_directories = false;
      if (anime_item && !anime_item->GetFolder().empty())
        skip_directories = true;
      scanner.options.skip_directories = skip_directories;
      scanner.options.skip_files = false;
      scanner.options.skip_subdirectories = false;
      if (scanner.Search(folder)) {
        found = true;
        break;
      }
    }
  }

  if (!silent) {
    ui::taskbar_list.SetProgressState(TBPF_NOPROGRESS);
    ui::SetSharedCursor(IDC_ARROW);
    ui::ClearStatusText();
  }

  ui::OnScanAvailableEpisodesFinished();
}

void ScanAvailableEpisodesQuick() {
  ScanAvailableEpisodesQuick(anime::ID_UNKNOWN);
}

void LinkLibraryFoldersAsync() {
  static std::atomic<bool> running{false};
  if (running.exchange(true))
    return;

  const auto roots = taiga::settings.GetLibraryFolders();
  base::GuardedThread([roots]() {
    // (root, name) of every folder up to three levels below a library folder
    std::vector<std::pair<std::wstring, std::wstring>> found;
    std::function<void(const std::wstring&, int)> walk = [&](const std::wstring& dir, int depth) {
      WIN32_FIND_DATAW data;
      const HANDLE handle = ::FindFirstFileExW((AddTrailingSlash(dir) + L"*").c_str(), FindExInfoBasic, &data,
                                               FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
      if (handle == INVALID_HANDLE_VALUE)
        return;
      do {
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || data.cFileName[0] == L'.' ||
            (data.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN))
          continue;
        const std::wstring name = data.cFileName;
        if (IsSetAsideName(name))
          continue;
        found.emplace_back(dir, name);
        if (depth < 3)
          walk(AddTrailingSlash(dir) + name, depth + 1);
      } while (::FindNextFileW(handle, &data));
      ::FindClose(handle);
    };
    for (const auto& root : roots) {
      if (FolderExists(root))
        walk(root, 1);
    }
    ui::PostToUi([found = std::move(found)]() {
      running = false;
      track::scanner.LinkFolders(found);
      ScanAvailableEpisodesQuick();
    });
  }, [](const std::string& what) {
    running = false;
    LOGE(L"Could not link library folders: {}", StrToWstr(what));
  }).detach();
}

namespace {

// A full quick scan lists every anime folder, which is slow on network
// shares. Listing happens on a worker thread; recognition and updating the
// anime items still happen on the UI thread, as before.
struct QuickScanFolder {
  int anime_id = anime::ID_UNKNOWN;
  std::wstring folder;
  std::vector<base::FileSearchResult> files;
};

struct QuickScanListing {
  uint64_t min_file_size = 0;
  std::vector<QuickScanFolder> folders;
};

std::atomic<bool> quick_scan_running{false};

void StartQuickScanListing() {
  if (quick_scan_running.exchange(true))
    return;  // already running; the next timer tick will catch up

  auto listing = std::make_unique<QuickScanListing>();
  listing->min_file_size = taiga::settings.GetLibraryFileSizeThreshold();

  for (auto it = anime::db.items.rbegin(); it != anime::db.items.rend(); ++it) {
    const auto folder = it->second.GetFolder();
    if (folder.empty())
      continue;
    QuickScanFolder entry;
    entry.anime_id = it->second.GetId();
    entry.folder = folder;
    listing->folders.push_back(std::move(entry));
  }

  const HWND hwnd = ui::DlgMain.GetWindowHandle();

  base::GuardedThread([listing = std::move(listing), hwnd]() mutable {
    base::FileSearch search;
    search.options.log_errors = false;
    search.options.skip_directories = true;
    search.options.skip_files = false;
    search.options.skip_subdirectories = false;
    search.options.min_file_size = listing->min_file_size;

    for (auto& entry : listing->folders) {
      if (!FolderExists(entry.folder))
        continue;
      auto& files = entry.files;
      search.Search(entry.folder, nullptr,
                    [&files](const base::FileSearchResult& result) {
                      files.push_back(result);
                      return false;
                    });
    }

    auto* raw = listing.release();
    if (!hwnd || !::PostMessage(hwnd, WM_TAIGA_QUICKSCAN, 0,
                                reinterpret_cast<LPARAM>(raw))) {
      delete raw;
      quick_scan_running = false;
    }
  }, [](const std::string& what) {
    quick_scan_running = false;
    LOGE(L"Quick scan failed: {}", StrToWstr(what));
  }).detach();
}

}  // namespace

void OnQuickScanListed(void* data) {
  using track::scanner;

  std::unique_ptr<QuickScanListing> listing(
      static_cast<QuickScanListing*>(data));
  quick_scan_running = false;

  for (const auto& entry : listing->folders) {
    if (entry.files.empty())
      continue;

    scanner.set_anime_id(entry.anime_id);
    scanner.set_episode_number(0);
    scanner.options.min_file_size = listing->min_file_size;
    scanner.options.skip_directories = true;
    scanner.options.skip_files = false;
    scanner.options.skip_subdirectories = false;

    scanner.Replay(entry.files);
  }

  ui::OnScanAvailableEpisodesFinished();
}

void ScanAvailableEpisodesQuick(int anime_id) {
  using track::scanner;

  if (anime_id == anime::ID_UNKNOWN) {
    StartQuickScanListing();
    return;
  }

  for (auto it = anime::db.items.rbegin();
       it != anime::db.items.rend(); ++it) {
    anime::Item& anime_item = it->second;

    if (anime_id != anime::ID_UNKNOWN && anime_item.GetId() != anime_id)
      continue;

    const auto folder = anime_item.GetFolder();

    if (folder.empty() || !FolderExists(folder))
      continue;

    scanner.set_anime_id(anime_item.GetId());
    scanner.set_episode_number(0);
    scanner.options.min_file_size =
        taiga::settings.GetLibraryFileSizeThreshold();
    scanner.options.skip_directories = true;
    scanner.options.skip_files = false;
    scanner.options.skip_subdirectories = false;

    scanner.Search(folder);
  }

  ui::OnScanAvailableEpisodesFinished();
}
