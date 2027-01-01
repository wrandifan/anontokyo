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

// Helpers shared by the planners (planner.cpp, reports.cpp). Not public API.

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "organize/planner.h"

namespace organize::detail {

namespace fs = std::filesystem;

inline constexpr wchar_t kDuplicatesFolder[] = L"Duplicates";
// Backups of files whose subtitles were embedded; ignored by every scan.
inline constexpr wchar_t kOriginalsFolder[] = L"Originals";
inline constexpr wchar_t kSkipMarker[] = L".noorganize";
inline constexpr double kFolderMatchMin = 0.60;  // folder name vs AniList title

std::wstring Capitalize(const std::wstring& s);
bool IsSeasonName(const std::wstring& s);  // Winter / Spring / Summer / Fall
bool IsYearName(const std::wstring& s);    // four digits

std::wstring Num2(int n);  // zero padded to two digits
std::wstring Percent(double score);  // "85%"
std::wstring RelPath(const fs::path& path, const fs::path& base);
std::wstring Key(const fs::path& p);  // os.path.normcase equivalent

// Names in a folder in the OS's own order (like os.listdir), without junctions and symlinks. Empty on
// error: a folder that could not be read completely is remembered for NoteListErrors.
std::vector<fs::directory_entry> ListDir(const fs::path& dir);
void ForgetListErrors();
// Reports (and forgets) the folders ListDir could not read on this thread.
void NoteListErrors(std::vector<Finding>& findings, std::vector<std::wstring>& console);

// Logs the move, then makes it. false = not moved (a finding says why). A log that cannot be written
// sets plan.stopped, and nothing further is moved in this run.
bool LoggedMove(Plan& plan, UndoLog& undo, const fs::path& from, const fs::path& to);

// True when the two paths are the same file and the name needs no case change.
bool IsSameName(const fs::path& from, const fs::path& to);

// What tells apart equal episode numbers in one show folder: the season (the folder's own when the
// file names none) and markers such as OVA, SP or "Part 2" that the folder's name does not have.
std::pair<int, std::wstring> SeasonAndKind(const std::wstring& file, const fs::path& folder);

struct WalkEntry {
  fs::path root;
  std::vector<std::wstring> dirs;
  std::vector<std::wstring> files;
};
// os.walk over `base`, pruning skipped folders: the skip list (any depth,
// case-insensitive), hidden, __pycache__, Duplicates, and folders with a
// .noorganize marker. With prune=false it walks everything.
void Walk(const fs::path& base, const Options& options, bool prune,
          const std::function<void(const WalkEntry&)>& visit);

// <Year>\<Season>\<Show> folders under the library root, sorted.
struct ShowFolder {
  std::wstring year, season, name;
  fs::path path;
};
std::vector<ShowFolder> ListShows(const fs::path& root);

fs::path MediaFolder(const fs::path& root, int year, const std::wstring& season,
                     const std::wstring& title);

struct MovieTarget {
  fs::path folder;
  std::wstring name;
};
// The movie/OVA rule for a video with no episode number. nullopt = leave the file as is
// (a Finding explains why, unless it is simply not a movie candidate).
std::optional<MovieTarget> PlanMovieFile(const Options& options, Matcher& matcher, const fs::path& dir,
                                         const std::wstring& file, Plan& plan);

// Applies or just previews one move. Mirrors the prototype's do_move.
class MoveSink {
public:
  enum class Result { Done, Unchanged, Conflict, Failed };
  MoveSink(Plan& plan, UndoLog* undo) : plan_(plan), undo_(undo) {}
  // `logical_from` is where the file will be once earlier planned renames
  // happened (preview only); it decides "unchanged".
  Result Move(const fs::path& from, const fs::path& to, const std::string& reason,
              const fs::path* logical_from = nullptr);
  bool applying() const { return undo_ != nullptr; }

private:
  Plan& plan_;
  UndoLog* undo_;
  std::set<std::wstring> claimed_;
};

}  // namespace organize::detail
