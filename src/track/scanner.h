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

#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "base/file_search.h"
#include "track/episode.h"

namespace track {

class Scanner : public base::FileSearch {
public:
  bool Search(const std::wstring& root);
  // Processes files that were already listed (e.g. by a background thread),
  // exactly like Search() would. Returns true if the search can stop.
  bool Replay(const std::vector<base::FileSearchResult>& files);
  // Links shows to folders (root, name) named like the organizer names them; returns how many were linked.
  int LinkFolders(const std::vector<std::pair<std::wstring, std::wstring>>& folders);

  const std::wstring& path_found() const;

  void set_anime_id(int anime_id);
  void set_episode_number(int episode_number);
  void set_path_found(const std::wstring& path_found);

private:
  bool OnDirectory(const base::FileSearchResult& result);
  bool OnFile(const base::FileSearchResult& result);

  // Folder names the organizer creates (romaji title, sanitized, capped at 100 characters) -> anime id.
  // Such names do not parse back to the full title, so title recognition alone never links them.
  void BuildFolderIndex();

  std::unordered_map<std::wstring, int> folder_index_;
  std::optional<int> anime_id_;
  anime::Episode episode_;
  int episode_number_ = 0;
  std::wstring path_found_;
};

inline Scanner scanner;

}  // namespace track

void ScanAvailableEpisodes(bool silent);
void ScanAvailableEpisodes(bool silent, int anime_id, int episode_number);
void ScanAvailableEpisodesQuick();
void ScanAvailableEpisodesQuick(int anime_id);
// Lists the library's folders (three levels, no files) on a worker thread and links every show whose
// folder is named like the organizer names them; then runs a quick scan. Cheap enough for startup.
void LinkLibraryFoldersAsync();
// Called on the UI thread when the background file listing is ready
void OnQuickScanListed(void* listing);
