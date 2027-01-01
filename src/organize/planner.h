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

// The library workflows, ported from the Python prototype (organize.py,
// fix.py, dedupe.py, missing.py, audit.py). Each one builds a plan first;
// with Options::undo set it also applies every move as it goes (always logged
// first, never overwriting). Anything questionable becomes a Finding for the
// Review tab instead of a dialog.

#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "organize/catalog.h"
#include "organize/matcher.h"
#include "organize/mover.h"
#include "organize/relations.h"

namespace organize {

struct Finding {
  std::string kind;                    // stable id, e.g. "low-match", "conflict"
  std::wstring path;
  std::wstring reason;
  std::vector<std::wstring> details;   // candidates, duplicate copies, ...
};

struct PlanItem {
  Move move;
  std::string reason;  // "move", "rename", "folder", "extra", "unknown", "duplicate"
};

// Files that are still being downloaded are left alone by every planner (organize, fix, dedupe,
// reports): renaming or moving a file under a torrent client breaks the download. A file counts as
// downloading when it was written to in the last `idle_seconds`, when a download control file sits
// next to it (".aria2", ".part", ".!qB", ".bc!", ".!ut"), or when another program has it open for
// writing. 0 (the default) turns the check off.
void SetDownloadGuard(int idle_seconds);
// The names the guard kept back on this thread since the last call (cleared by the call).
std::vector<std::wstring> TakeInProgressFiles();
struct Plan;
void NoteInProgress(Plan& plan);  // internal: logs the files the guard kept back

struct Options {
  std::filesystem::path root;  // library root, e.g. Z:\anime
  std::set<std::wstring> skip_folders;                       // compared case-insensitively
  std::vector<std::wstring> preferred_groups{L"ASW", L"SubsPlease"};  // best first
  UndoLog* undo = nullptr;     // set = apply (log first, then move); null = preview only
  // Files with no episode number that match a one-episode MOVIE/OVA/SPECIAL entry are
  // named "[Group] Title [tags].ext"; anything else without an episode goes to Review.
  bool movie_rule = true;

  static std::set<std::wstring> DefaultSkipFolders();
};

struct Plan {
  std::vector<PlanItem> items;
  std::vector<Finding> findings;
  std::vector<std::wstring> log;      // plan lines, as the prototype printed them
  std::vector<std::wstring> console;  // everything the prototype printed
  std::map<std::string, int> counts;
  bool stopped = false;  // the undo log could not be written: nothing further is moved
};

struct Report {
  std::vector<std::wstring> lines;    // the report file
  std::vector<std::wstring> console;
  std::vector<Finding> findings;
  std::map<std::wstring, int> summary;
};

// Moves new files into Year\Season\Show (organize.py).
Plan PlanOrganize(const Options& options, Matcher& matcher, const Relations& relations);

// Repairs organized folders: romaji folder names, standard file names,
// misfiled / continuously numbered episodes, Unknown\ (fix.py).
Plan PlanFix(const Options& options, Matcher& matcher, ICatalog& folder_lookup,
             const Relations& relations);

// Moves the losing copy of a duplicate episode to <show>\Duplicates (dedupe.py).
Plan PlanDedupe(const Options& options);

// Read only: subtitle files in show folders that have no video with the same
// name next to them (kind "orphan-subtitle", path = the subtitle file).
Plan CheckSubtitles(const Options& options);

// Read-only checks (missing.py, audit.py).
Report RunMissing(const Options& options, ICatalog& catalog, const Relations& relations);
Report RunAudit(const Options& options, ICatalog& catalog, const Relations& relations);

// audit.lookup: best AniList entry for a folder name (variants, perPage 6).
// {nullopt, 0} when nothing is found or the lookup failed.
std::pair<std::optional<Media>, double> LookupFolder(ICatalog& catalog,
                                                     const std::wstring& name);

}  // namespace organize
