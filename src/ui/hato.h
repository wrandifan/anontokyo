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
#include <string>
#include <vector>

namespace ui {

// Runs a console helper without a window. `on_data` gets stdout and stderr as they arrive. The child
// inherits only its own pipe. It is killed (with anything it started) after `idle_timeout_ms` without
// output, or `total_timeout_ms` in all. Returns the exit code, or one of the two values below.
constexpr int kRunNotStarted = -1000;
constexpr int kRunTimedOut = -1001;
int RunHidden(const std::wstring& command_line, const std::wstring& working_directory,
              unsigned long idle_timeout_ms, unsigned long total_timeout_ms,
              const std::function<void(const char*, size_t)>& on_data);

// Fetches Japanese subtitles for the given video files with the bundled Hato
// helper (hato\hato-cli.exe next to the program), which downloads them from
// jimaku.cc and saves each beside its video as "<video name>.ja.<ext>".
//
// Plans first (Hato's --dry-run: nothing downloaded or written), asks the user
// to confirm, then downloads. Runs in the background; `on_finished` is called
// on the UI thread when everything is done or the user declined.
//
// `unattended` (auto-organize): no questions and no message boxes; groups are chosen by the saved
// default and exclusion settings, folder by folder, and a missing API key just skips the run.
//
// `preferred_groups` are subtitle release groups on jimaku.cc to try first (for
// example "NanakoRaws"); empty means Hato's own default.
void FetchJapaneseSubtitles(const std::vector<std::wstring>& videos,
                            std::function<void()> on_finished = nullptr,
                            const std::vector<std::wstring>& preferred_groups = {},
                            bool unattended = false);

// The per-anime Japanese subtitle group preference, kept in data\subtitle_groups.json.
std::vector<std::wstring> GetSubtitleGroups(int anime_id);
void SetSubtitleGroups(int anime_id, const std::vector<std::wstring>& groups);

// Subtitle release groups that are never used (blanket exclusion). Default:
// "Nekomoe kissaten&LoliHouse".
std::vector<std::wstring> GetExcludedGroups();
void SetExcludedGroups(const std::vector<std::wstring>& groups);

// Runs a function on the UI thread (posts to the main window).
void PostToUi(std::function<void()> function);

}  // namespace ui
