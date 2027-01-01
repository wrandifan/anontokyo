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
#include <optional>
#include <string>
#include <vector>

namespace organize {

// One opening, ending or insert song of a show, from AnisongDB (community database).
struct Song {
  std::wstring type;      // "Opening 1", "Ending 2", "Insert Song"
  std::wstring name, artist, composer, arranger;
  double difficulty = 0;  // AMQ difficulty, 0 = unknown
  std::string audio, video_hq, video_mq;  // file names on animemusicquiz.com, may be empty
};

// Is this a plain media file name ([A-Za-z0-9._-], .mp3/.webm/.mp4/.ogg/.m4a)? Names come from a
// community database and end up on a command line, so anything else is rejected.
bool IsSafeSongFile(const std::string& file);

// Public link for a file name from AnisongDB.
std::string SongFileUrl(const std::string& file);

// Looks up the songs of an AniList show: AniList gives the MyAnimeList id, AnisongDB the songs.
// Results are cached for a week in `cache_dir\<id>.json`. Only this call talks to the network.
// nullopt on failure (`error` says why); an empty list means AnisongDB knows no songs.
std::optional<std::vector<Song>> FetchSongs(int anilist_id, const std::filesystem::path& cache_dir,
                                            bool force, std::wstring* error);

}  // namespace organize
