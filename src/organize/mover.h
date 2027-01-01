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

// The one place that moves library files. Rules (see docs/LIBRARY-RULES.md):
//  * plan first: PlanMoves() touches nothing, its result is the preview;
//  * never overwrite, never delete (only folders we emptied are removed);
//  * every move is written to the undo log *before* it happens, so a crash can
//    never leave an unlogged move;
//  * the undo log has the same JSON shape as the Python prototype's
//    *_undo.json: [{"from": <where the file is now>, "to": <original path>}].

#include <filesystem>
#include <string>
#include <vector>

#include "organize/path_map.h"

namespace organize {

struct Move {
  std::filesystem::path from;
  std::filesystem::path to;
};

enum class MoveStatus {
  Ready,              // will be moved
  Unchanged,          // from and to are the same file
  MissingSource,      // source does not exist
  DestinationExists,  // something is already at the destination
  DestinationClaimed  // an earlier move in this plan targets the same path
};

struct PlannedMove {
  Move move;
  MoveStatus status = MoveStatus::Ready;
};

const char* ToString(MoveStatus status);

// Checks every move against the disk and against each other. Does not modify
// anything. `paths` (optional) makes `Z:\x` and `\\NAS\share\x` compare equal.
std::vector<PlannedMove> PlanMoves(const std::vector<Move>& moves,
                                   const PathMap* paths = nullptr);

class UndoLog {
public:
  explicit UndoLog(std::filesystem::path file);

  const std::filesystem::path& file() const { return file_; }
  size_t size() const { return entries_.size(); }

  // Records `applied` (applied.from -> applied.to) and saves the file.
  bool Append(const Move& applied, std::wstring* error = nullptr);
  // Removes the last entry again (used when the move it announced failed).
  bool DropLast(std::wstring* error = nullptr);

  // Reads a log written by this class or by the prototype. Returns false and
  // sets `error` if the file cannot be read or parsed.
  static bool Load(const std::filesystem::path& file,
                   std::vector<Move>* undo_entries, std::wstring* error);

private:
  bool Save(std::wstring* error) const;

  std::filesystem::path file_;
  std::vector<Move> entries_;  // from = current location, to = original
};

struct ApplyResult {
  size_t moved = 0;
  size_t skipped = 0;  // plan entries that were not Ready
  size_t failed = 0;
  std::vector<std::wstring> errors;
};

// Moves every Ready entry, logging each to `log` first. Entries that are not
// Ready are counted and left alone. Stops creating new moves after the first
// log write failure.
ApplyResult ApplyMoves(const std::vector<PlannedMove>& plan, UndoLog& log);

struct UndoResult {
  size_t restored = 0;
  size_t skipped = 0;  // file missing at its logged location, or original taken
  std::vector<std::wstring> messages;
};

// Reverses a log in reverse order. Never overwrites.
UndoResult UndoMoves(const std::filesystem::path& log_file);

// True when `to` is `from` with only the last name's letter case changed.
bool IsCaseOnlyRename(const std::filesystem::path& from, const std::filesystem::path& to);

// Moves one file without overwriting: rename, or copy + size check + remove
// when the destination is on another volume. Creates the destination folder.
bool MoveFileNoOverwrite(const std::filesystem::path& from,
                         const std::filesystem::path& to, std::wstring* error);

// Removes `dir` if it is empty, then each empty parent, stopping before
// `stop_at` (which is never removed). Returns the number of folders removed.
size_t PruneEmptyFolders(std::filesystem::path dir,
                         const std::filesystem::path& stop_at);

// Every file moved since the last call remembers its source folder (on the thread that moved it). PruneMovedSources removes those that
// are empty now (and their empty parents) inside `stop_at`, and forgets them. Only truly empty folders are
// removed, never one that still holds any file. Turn it off with SetPruneEmptyFolders(false).
void SetPruneEmptyFolders(bool enabled);
size_t PruneMovedSources(const std::filesystem::path& stop_at);
void ForgetMovedSources();  // drops what this thread remembered (a new run starts)

}  // namespace organize
