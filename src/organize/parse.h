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

#include <optional>
#include <string>
#include <vector>

namespace organize {

// The Anitomy fields the organizer uses (several values are kept as lists).
struct RawFields {
  std::wstring title;
  std::wstring group;
  std::wstring version;
  std::wstring resolution;
  std::vector<std::wstring> seasons;
  std::vector<std::wstring> episodes;
  std::vector<std::wstring> video_terms;
  std::vector<std::wstring> audio_terms;
};

RawFields ParseRaw(const std::wstring& filename);
// Files like "S01E01-Episode Title [CRC].mkv" have no show name: take it from
// the parent folder's name (`folder` is the folder's path or name).
RawFields FillFromFolder(RawFields fields, const std::wstring& folder);

struct ParsedName {
  std::wstring title;
  int season = 1;
  std::optional<int> episode;  // none for batches, specials (S00) and unparsable names
  std::wstring ext;            // with dot, original case
};

// Title/season/episode of a file. A season above 1 is appended to the title
// ("Show Season 2") so AniList can find the right cour.
ParsedName ParseFilename(const std::wstring& filename,
                         const std::wstring& folder = L"");

// "[Group] Title - 12v2 [1080p HEVC x265 10Bit][AAC].ext". `title` and
// `episode` override the parsed values (used when anime-relations redirects
// the episode). Returns `filename` unchanged if it cannot be read as a single
// episode, or if it is already clean.
std::wstring BuildNewName(const std::wstring& filename,
                          const std::optional<std::wstring>& title = {},
                          const std::optional<int>& episode = {},
                          const std::wstring& folder = L"");

// "[Group] Title [1080p HEVC][AAC].ext": the name for a movie/OVA (no episode number).
std::wstring BuildMovieName(const std::wstring& filename, const std::wstring& title,
                            const std::wstring& folder = L"");

// The leading "[Group]" of a name, or "".
std::wstring ExtractSubgroup(const std::wstring& name);

}  // namespace organize
