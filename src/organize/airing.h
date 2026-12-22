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

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace organize {

// One episode about to air, from AniList's public airing schedule.
struct Airing {
  int media_id = 0;
  std::wstring title_romaji, title_english;
  std::string format;      // "TV", "MOVIE", ...
  std::string country;     // "JP", "CN", "KR", "TW", ...
  int episode = 0;
  long long airing_at = 0;  // unix time
  std::string cover_url;
};

// Everything that airs between `from` and `to` (unix time, exclusive), adult
// titles left out. Read only. `progress` gets the page number being fetched.
// nullopt on a network or rate-limit failure (`error` says why).
std::optional<std::vector<Airing>> FetchAiring(long long from, long long to,
                                               const std::function<void(int)>& progress,
                                               std::wstring* error);

}  // namespace organize
