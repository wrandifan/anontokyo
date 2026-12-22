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

#include <filesystem>
#include <utility>
#include <vector>

namespace organize {

// Maps alternative spellings of the same location (for example the share
// \\NAS\share\anime and the drive letter Z:\anime) to one canonical form,
// so paths can be compared and used as map keys.
class PathMap {
public:
  // Paths that start with `alias` (compared case-insensitively, on whole path
  // components) are rewritten to start with `canonical`.
  void AddAlias(const std::filesystem::path& alias,
                const std::filesystem::path& canonical);

  // Normalizes separators and "." / ".." and applies the first matching alias.
  std::filesystem::path Canonical(const std::filesystem::path& path) const;

  // Canonical form, lower-cased: use for equality and as a set/map key.
  std::wstring Key(const std::filesystem::path& path) const;

private:
  std::vector<std::pair<std::filesystem::path, std::filesystem::path>> aliases_;
};

// Lower-cased, separator-normalized key without any alias mapping.
std::wstring PathKey(const std::filesystem::path& path);

}  // namespace organize
