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

#include <cstdint>
#include <string>
#include <vector>

namespace organize {

// What is stored for one video file. The group comes from the file name; for
// .mkv files the resolution, codecs and subtitle tracks are read from the
// container (the file name's tags are the fallback).
// Episode numbers from 1 to `expected` that none of the files covers. `episode_fields` are the
// LocalFile::episode strings ("12", "01-02", "12v2", "" ...). Files numbered above `expected`
// mean the folder counts differently from AniList (continuous numbering across seasons), so the
// check does not apply: `*numbering_differs` is set and the result is empty.
std::vector<int> MissingEpisodes(const std::vector<std::wstring>& episode_fields, int expected,
                                 bool* numbering_differs = nullptr);

// {7,8,9,10,12} -> "7-10, 12"
std::wstring FormatEpisodeRanges(const std::vector<int>& episodes);

struct LocalFile {
  std::wstring path;
  std::wstring name;
  std::wstring episode;     // "12", "01-02" or empty
  std::wstring group;       // fansub group
  std::wstring resolution;  // "1080p"
  std::wstring video;       // "HEVC x265 10Bit"
  std::wstring audio;       // "AAC"
  std::vector<std::wstring> subtitles;  // separate files, e.g. "ja.srt"
  std::wstring embedded_subtitles;      // tracks inside the file, e.g. "ja ass, en srt"
  uint64_t size = 0;
};

// Lists the video files under `folder` (recursively, hidden files skipped) with
// the subtitle files stored next to them. Sorted by episode, then name. Stops
// after `limit` videos.
std::vector<LocalFile> ScanLocalFiles(const std::wstring& folder, size_t limit = 2000);

// Details of a single video file (container probe for .mkv, external subtitles
// found next to it).
LocalFile DescribeLocalFile(const std::wstring& path);

// True when the file has Japanese subtitles: a "ja"/"jpn"/"jp" subtitle file
// next to it or a Japanese track inside the container.
bool HasJapaneseSubtitles(const LocalFile& file);

}  // namespace organize
