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

#include "../third_party/doctest.h"

#include "organize/local_files.h"

using namespace organize;

TEST_CASE("Missing episodes: gaps, ranges, versions and other numbering") {
  // Youjo Senki II: 1-6 and 11 of 12 on disk
  const std::vector<std::wstring> have{L"01", L"02", L"03", L"04", L"05", L"06", L"11"};
  const auto missing = MissingEpisodes(have, 12);
  CHECK(missing == std::vector<int>{7, 8, 9, 10, 12});
  CHECK(FormatEpisodeRanges(missing) == L"7-10, 12");

  CHECK(MissingEpisodes({L"01-02", L"03v2", L"04"}, 4).empty());           // ranges and versions count
  CHECK(FormatEpisodeRanges({3, 4}) == L"3, 4");
  CHECK(FormatEpisodeRanges({}) == L"");

  bool differs = false;  // second cour numbered 13-24 while AniList counts 12: not comparable
  CHECK(MissingEpisodes({L"13", L"14"}, 12, &differs).empty());
  CHECK(differs);

  CHECK(MissingEpisodes({L"12.5"}, 12).empty());   // a special says nothing about regular episodes
  CHECK(MissingEpisodes({L"", L""}, 12).empty());  // nothing numbered, nothing to compare
}
