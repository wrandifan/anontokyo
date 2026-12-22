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

#include "organize/path_map.h"

#include <algorithm>
#include <cwctype>

namespace fs = std::filesystem;

namespace organize {

namespace {

std::wstring Lower(std::wstring s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
  return s;
}

fs::path Normalize(const fs::path& path) {
  auto normal = path.lexically_normal();
  normal.make_preferred();
  // A trailing separator would leave an empty last component; drop it.
  if (!normal.has_filename() && normal.has_relative_path())
    normal = normal.parent_path();
  return normal;
}

// True if `prefix` is a leading run of whole components of `path`
// (case-insensitive).
bool HasPrefix(const fs::path& path, const fs::path& prefix, fs::path* rest) {
  auto p = path.begin();
  auto q = prefix.begin();
  for (; q != prefix.end(); ++p, ++q) {
    if (p == path.end()) return false;
    if (Lower(p->wstring()) != Lower(q->wstring())) return false;
  }
  fs::path tail;
  for (; p != path.end(); ++p) tail /= *p;
  *rest = tail;
  return true;
}

}  // namespace

void PathMap::AddAlias(const fs::path& alias, const fs::path& canonical) {
  aliases_.emplace_back(Normalize(alias), Normalize(canonical));
}

fs::path PathMap::Canonical(const fs::path& path) const {
  const auto normal = Normalize(path);
  for (const auto& [alias, canonical] : aliases_) {
    fs::path rest;
    if (HasPrefix(normal, alias, &rest)) return Normalize(canonical / rest);
  }
  return normal;
}

std::wstring PathMap::Key(const fs::path& path) const {
  return Lower(Canonical(path).wstring());
}

std::wstring PathKey(const fs::path& path) {
  return Lower(Normalize(path).wstring());
}

}  // namespace organize
