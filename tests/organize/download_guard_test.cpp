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

#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>

#include "organize/internal.h"
#include "organize/planner.h"

namespace fs = std::filesystem;

namespace {
void Make(const fs::path& file, int age_seconds) {
  fs::create_directories(file.parent_path());
  std::ofstream(file) << "x";
  fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::seconds(age_seconds));
}
std::set<std::wstring> Names(const fs::path& dir) {
  std::set<std::wstring> names;
  for (const auto& e : organize::detail::ListDir(dir)) names.insert(e.path().filename().wstring());
  return names;
}
}  // namespace

TEST_CASE("Download guard: recent, control-file and locked videos are kept back") {
  const auto dir = fs::temp_directory_path() / L"anontokyo-guard-test";
  fs::remove_all(dir);
  Make(dir / L"old.mkv", 3600);                    // untouched for an hour: fine
  Make(dir / L"fresh.mkv", 5);                     // written 5 s ago: still downloading
  Make(dir / L"torrent.mkv", 3600);                // old, but a control file sits next to it
  Make(dir / L"torrent.mkv.aria2", 3600);
  Make(dir / L"fresh.ja.srt", 5);                  // subtitles are held back too
  Make(dir / L"notes.txt", 5);                     // not media: never held back

  organize::SetDownloadGuard(0);                   // off: everything is listed
  CHECK(Names(dir).size() == 6);

  organize::SetDownloadGuard(300);
  organize::TakeInProgressFiles();
  const auto names = Names(dir);
  CHECK(names.count(L"old.mkv"));
  CHECK(names.count(L"notes.txt"));
  CHECK_FALSE(names.count(L"fresh.mkv"));
  CHECK_FALSE(names.count(L"torrent.mkv"));
  CHECK_FALSE(names.count(L"fresh.ja.srt"));
  CHECK(organize::TakeInProgressFiles().size() == 3);

  organize::SetDownloadGuard(0);
  fs::remove_all(dir);
}
