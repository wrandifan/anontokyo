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

// Text helpers ported from the Python prototype (organize.py). Behavior is
// pinned by differential tests against that prototype; see
// docs/LIBRARY-RULES.md for the rules they implement.

#include <optional>
#include <string>
#include <utility>

namespace organize {

inline constexpr size_t kMaxNameLength = 100;  // keeps full paths under MAX_PATH

std::wstring FromUtf8(const std::string& s);
std::string ToUtf8(const std::wstring& s);

bool IsSpace(wchar_t c);
std::wstring Strip(const std::wstring& s);  // Python str.strip()
std::wstring StripChars(const std::wstring& s, const std::wstring& chars,
                        bool left, bool right);
std::wstring CollapseSpaces(const std::wstring& s);  // \s+ -> " ", then strip
std::wstring ToLowerAscii(std::wstring s);

// Python os.path.splitext: {"name", ".ext"}; leading dots do not start an extension.
std::pair<std::wstring, std::wstring> SplitExt(const std::wstring& filename);

bool IsVideoExt(const std::wstring& ext);     // case-insensitive, with dot
bool IsSubtitleExt(const std::wstring& ext);  // case-insensitive, with dot

// Replaces characters that are invalid in Windows file names with spaces.
std::wstring SanitizeName(const std::wstring& name);
// Sanitized and capped at kMaxNameLength at a word boundary. Trailing dots and
// spaces are removed only for folders (strip_dot); file titles keep them.
std::wstring FolderName(const std::wstring& title, bool strip_dot = true);

// A plain non-negative number (up to nine digits), or nothing: never throws like std::stoi.
std::optional<int> ParseNumber(const std::wstring& s);

// The season a title names ("Season 2", "2nd Season", "Second Season", "S2", "II".."VI"), 0 if none.
// `loose` also reads a bare trailing number ("Yuru Yuri 2"), which AniList titles use.
int SeasonNumber(const std::wstring& title, bool loose = false);

// "[a-z0-9]+" runs of the lower-cased text, joined by single spaces.
std::wstring NormalizeForMatch(const std::wstring& s);
// difflib.SequenceMatcher(None, a, b).ratio(), including its autojunk rule.
double SequenceRatio(const std::wstring& a, const std::wstring& b);

// Name without extension and without a trailing subtitle language tag (.ja).
std::wstring VideoStem(const std::wstring& filename);

// NCOP/NCED/PV/... : not an episode.
bool IsExtra(const std::wstring& filename);
// Show title for an extra: "[Grp] Show - NCOP1 [BD].mkv" -> "Show".
std::wstring ExtraTitle(const std::wstring& filename);

}  // namespace organize
