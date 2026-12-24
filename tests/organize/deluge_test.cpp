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

#include "organize/deluge.h"

TEST_CASE("Deluge: files of unfinished torrents are recognized by their path") {
  organize::SetUnfinishedFilesForTest({"[ASW] Sakugan (Batch)/[ASW] Sakugan - 02 [1080p].mkv", "single.mkv"});
  CHECK(organize::IsInUnfinishedTorrent(L"Z:\\anime\\[ASW] Sakugan (Batch)\\[ASW] Sakugan - 02 [1080p].mkv"));
  CHECK(organize::IsInUnfinishedTorrent(L"\\\\TRUENAS\\smoge\\anime\\[asw] sakugan (batch)\\[ASW] SAKUGAN - 02 [1080p].MKV"));
  CHECK(organize::IsInUnfinishedTorrent(L"Z:\\anime\\single.mkv"));
  // same file name in another folder is not the torrent's file
  CHECK_FALSE(organize::IsInUnfinishedTorrent(L"Z:\\anime\\2021\\Fall\\Sakugan\\[ASW] Sakugan - 02 [1080p].mkv"));
  CHECK_FALSE(organize::IsInUnfinishedTorrent(L"Z:\\anime\\notsingle.mkv"));
  organize::SetDeluge({});
  CHECK_FALSE(organize::IsInUnfinishedTorrent(L"Z:\\anime\\single.mkv"));
}

TEST_CASE("Deluge: only incomplete torrents count") {
  CHECK(organize::CountUnfinishedForTest(R"({"a":{"progress":100.0,"state":"Seeding"},"b":{"progress":2.6,"state":"Downloading"},"c":{"progress":0.0,"state":"Paused"},"d":{"progress":100.0,"state":"Checking"}})") == 3);
}
