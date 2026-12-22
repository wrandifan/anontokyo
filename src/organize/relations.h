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

// anime-relations (https://github.com/erengy/anime-relations) redirects a
// continuously numbered episode to the entry and number it really belongs to
// ("Jujutsu Kaisen S01E48" -> season 3, episode 1). Only AniList ids are used.

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace organize {

class Relations {
public:
  // Parses the text of anime-relations.txt; rules without AniList ids are ignored.
  static Relations Parse(const std::wstring& text);
  static Relations Load(const std::wstring& path);  // empty on error

  // Applies the first matching rule once (no chaining). Unchanged when none matches.
  std::pair<int, int> Redirect(int media_id, int episode) const;
  size_t size() const { return count_; }

private:
  struct Rule {
    int src_start;
    std::optional<int> src_end;  // none = open-ended ("171-?")
    int dst_id;
    int dst_start;
  };
  std::map<int, std::vector<Rule>> rules_;
  size_t count_ = 0;
};

}  // namespace organize
