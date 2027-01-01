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

#include "organize/mover.h"

#include <windows.h>

#include <atomic>
#include <fstream>
#include <set>
#include <sstream>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace organize {

namespace {

// Folders that files were moved out of, per thread: a run moves and prunes on its own thread, so moves
// made elsewhere (Review, undo) never widen what it prunes.
thread_local std::set<fs::path> t_sources;
std::atomic<bool> g_prune_enabled{true};

void RememberSource(const fs::path& dir) {
  if (!dir.empty()) t_sources.insert(dir);
}

// A path an undo entry may act on: a full path to something below a drive or share, without "..".
bool IsSensiblePath(const fs::path& path) {
  if (!path.is_absolute() || !path.has_relative_path() || !path.has_filename()) return false;
  for (const auto& part : path)
    if (part == "..") return false;
  return true;
}

std::wstring ErrorText(DWORD code) {
  wchar_t* buffer = nullptr;
  const DWORD length = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
          FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, code, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
  std::wstring text = length ? std::wstring(buffer, length) : L"error";
  if (buffer) LocalFree(buffer);
  while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' ||
                           text.back() == L' ' || text.back() == L'.'))
    text.pop_back();
  return text + L" (" + std::to_wstring(code) + L")";
}

void SetError(std::wstring* error, std::wstring text) {
  if (error) *error = std::move(text);
}

bool IsEmptyDirectory(const fs::path& dir) {
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return false;
  fs::directory_iterator it(dir, ec);
  return !ec && it == fs::directory_iterator();
}

}  // namespace

const char* ToString(MoveStatus status) {
  switch (status) {
    case MoveStatus::Ready: return "ready";
    case MoveStatus::Unchanged: return "unchanged";
    case MoveStatus::MissingSource: return "missing source";
    case MoveStatus::DestinationExists: return "destination exists";
    case MoveStatus::DestinationClaimed: return "destination claimed";
  }
  return "";
}

////////////////////////////////////////////////////////////////////////////////

std::vector<PlannedMove> PlanMoves(const std::vector<Move>& moves,
                                   const PathMap* paths) {
  const auto key = [&](const fs::path& p) {
    return paths ? paths->Key(p) : PathKey(p);
  };

  std::vector<PlannedMove> plan;
  plan.reserve(moves.size());
  std::set<std::wstring> claimed;

  for (const auto& move : moves) {
    PlannedMove planned{move, MoveStatus::Ready};
    std::error_code ec;
    const auto to_key = key(move.to);

    const bool case_only = key(move.from) == to_key && IsCaseOnlyRename(move.from, move.to);
    if (key(move.from) == to_key && !case_only) {
      planned.status = MoveStatus::Unchanged;
    } else if (!fs::exists(move.from, ec)) {
      planned.status = MoveStatus::MissingSource;
    } else if (claimed.count(to_key)) {
      planned.status = MoveStatus::DestinationClaimed;
    } else if (fs::exists(move.to, ec) && !(case_only && fs::equivalent(move.from, move.to, ec))) {
      planned.status = MoveStatus::DestinationExists;
    } else {
      claimed.insert(to_key);
    }
    plan.push_back(std::move(planned));
  }
  return plan;
}

////////////////////////////////////////////////////////////////////////////////

UndoLog::UndoLog(fs::path file) : file_(std::move(file)) {}

bool UndoLog::Append(const Move& applied, std::wstring* error) {
  entries_.push_back({applied.to, applied.from});
  if (Save(error)) return true;
  entries_.pop_back();
  return false;
}

bool UndoLog::DropLast(std::wstring* error) {
  if (entries_.empty()) return true;
  entries_.pop_back();
  return Save(error);
}

bool UndoLog::Save(std::wstring* error) const {
  nlohmann::json array = nlohmann::json::array();
  for (const auto& entry : entries_) {
    array.push_back({{"from", entry.from.u8string()},
                     {"to", entry.to.u8string()}});
  }

  std::error_code ec;
  if (file_.has_parent_path()) fs::create_directories(file_.parent_path(), ec);

  // Write a temporary file, then replace the log, so a crash never leaves a
  // half-written log behind.
  const auto temp = fs::path(file_.wstring() + L".tmp");
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) {
      SetError(error, L"Cannot write undo log: " + temp.wstring());
      return false;
    }
    out << array.dump(1, ' ', false);
    out.flush();
    if (!out) {
      SetError(error, L"Cannot write undo log: " + temp.wstring());
      return false;
    }
  }
  if (!MoveFileExW(temp.c_str(), file_.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    SetError(error, L"Cannot replace undo log: " + ErrorText(GetLastError()));
    return false;
  }
  return true;
}

bool UndoLog::Load(const fs::path& file, std::vector<Move>* undo_entries,
                   std::wstring* error) {
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    SetError(error, L"Cannot open undo log: " + file.wstring());
    return false;
  }
  std::stringstream buffer;
  buffer << in.rdbuf();

  const auto json = nlohmann::json::parse(buffer.str(), nullptr, false);
  if (!json.is_array()) {
    SetError(error, L"Undo log is not a valid JSON array: " + file.wstring());
    return false;
  }

  undo_entries->clear();
  for (const auto& item : json) {
    if (!item.is_object() || !item.contains("from") || !item.contains("to") ||
        !item["from"].is_string() || !item["to"].is_string()) {
      SetError(error, L"Undo log has a malformed entry: " + file.wstring());
      return false;
    }
    undo_entries->push_back(
        {fs::u8path(item["from"].get<std::string>()),
         fs::u8path(item["to"].get<std::string>())});
  }
  return true;
}

////////////////////////////////////////////////////////////////////////////////

bool IsCaseOnlyRename(const fs::path& from, const fs::path& to) {
  return PathKey(from) == PathKey(to) && from.filename().wstring() != to.filename().wstring();
}

bool MoveFileNoOverwrite(const fs::path& from, const fs::path& to,
                         std::wstring* error) {
  std::error_code ec;
  // Folders made for a move that then fails (path too long, file in use) are removed again.
  std::vector<fs::path> created;
  const auto remove_created = [&]() {
    for (const auto& dir : created) {
      std::error_code removed;
      fs::remove(dir, removed);  // fails, harmlessly, unless the folder is empty
    }
  };
  if (to.has_parent_path()) {
    for (auto dir = to.parent_path(); dir.has_relative_path() && !fs::exists(dir, ec); dir = dir.parent_path())
      created.push_back(dir);  // deepest first
    fs::create_directories(to.parent_path(), ec);
    if (ec) {
      SetError(error, L"Cannot create folder " + to.parent_path().wstring());
      remove_created();
      return false;
    }
  }
  // Without MOVEFILE_REPLACE_EXISTING this fails if `to` exists, so the
  // never-overwrite rule is enforced by the OS and not by a racy check.
  // COPY_ALLOWED covers a destination on another volume.
  if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_COPY_ALLOWED)) {
    SetError(error, ErrorText(GetLastError()));
    remove_created();
    return false;
  }
  RememberSource(from.parent_path());
  return true;
}

ApplyResult ApplyMoves(const std::vector<PlannedMove>& plan, UndoLog& log) {
  ForgetMovedSources();
  ApplyResult result;
  for (const auto& planned : plan) {
    if (planned.status != MoveStatus::Ready) {
      ++result.skipped;
      continue;
    }

    std::wstring error;
    if (!log.Append(planned.move, &error)) {
      ++result.failed;
      result.errors.push_back(error + L" (stopped, nothing further moved)");
      break;
    }
    if (MoveFileNoOverwrite(planned.move.from, planned.move.to, &error)) {
      ++result.moved;
    } else {
      ++result.failed;
      result.errors.push_back(planned.move.from.wstring() + L": " + error);
      std::wstring log_error;
      if (!log.DropLast(&log_error)) {
        result.errors.push_back(log_error);
        break;
      }
    }
  }
  return result;
}

UndoResult UndoMoves(const fs::path& log_file) {
  UndoResult result;
  std::vector<Move> entries;
  std::wstring error;
  if (!UndoLog::Load(log_file, &entries, &error)) {
    result.messages.push_back(error);
    return result;
  }

  for (auto it = entries.rbegin(); it != entries.rend(); ++it) {
    std::error_code ec;
    if (!IsSensiblePath(it->from) || !IsSensiblePath(it->to)) {
      ++result.skipped;
      result.messages.push_back(L"Cannot undo, not a full path: " + it->from.wstring() + L" -> " + it->to.wstring());
      continue;
    }
    const bool case_only = IsCaseOnlyRename(it->from, it->to) && fs::equivalent(it->from, it->to, ec);
    if (!fs::exists(it->from, ec) || (!case_only && fs::exists(it->to, ec))) {
      ++result.skipped;
      result.messages.push_back(L"Cannot undo: " + it->from.wstring());
    } else if (MoveFileNoOverwrite(it->from, it->to, &error)) {
      ++result.restored;
    } else {
      ++result.skipped;
      result.messages.push_back(L"Cannot undo: " + it->from.wstring() + L": " +
                                error);
    }
  }
  return result;
}

void SetPruneEmptyFolders(bool enabled) { g_prune_enabled = enabled; }

void ForgetMovedSources() { t_sources.clear(); }

size_t PruneMovedSources(const fs::path& stop_at) {
  std::set<fs::path> sources;
  sources.swap(t_sources);
  size_t removed = 0;
  if (!g_prune_enabled) return removed;
  for (const auto& dir : sources) removed += PruneEmptyFolders(dir, stop_at);
  return removed;
}

size_t PruneEmptyFolders(fs::path dir, const fs::path& stop_at) {
  size_t removed = 0;
  while (!dir.empty() && IsEmptyDirectory(dir)) {
    const auto relative = dir.lexically_relative(stop_at);
    // Only folders strictly inside stop_at are eligible.
    if (relative.empty() || relative == "." || *relative.begin() == "..") break;

    std::error_code ec;
    if (!fs::remove(dir, ec) || ec) break;
    ++removed;
    dir = dir.parent_path();
  }
  return removed;
}

}  // namespace organize
