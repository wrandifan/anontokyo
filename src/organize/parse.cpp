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

#include "organize/parse.h"

#include <algorithm>
#include <regex>

#include <anitomy/anitomy/anitomy.h>
#include "organize/text.h"

namespace organize {

namespace {

bool IsDigits(const std::wstring& s) {
  return !s.empty() && std::all_of(s.begin(), s.end(), [](wchar_t c) {
    return c >= L'0' && c <= L'9';
  });
}

int ToInt(const std::wstring& s) {
  long long value = 0;
  for (const wchar_t c : s) {
    value = value * 10 + (c - L'0');
    if (value > 1000000000) return 1000000000;
  }
  return static_cast<int>(value);
}

std::wstring BaseName(std::wstring path) {
  while (!path.empty() && (path.back() == L'\\' || path.back() == L'/'))
    path.pop_back();
  const auto slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring First(const std::vector<std::wstring>& values) {
  return values.empty() ? L"" : values.front();
}

std::wstring Join(const std::vector<std::wstring>& values) {
  std::wstring out;
  for (const auto& v : values) {
    if (v.empty()) continue;
    if (!out.empty()) out += L' ';
    out += v;
  }
  return out;
}

}  // namespace

RawFields ParseRaw(const std::wstring& filename) {
  anitomy::Anitomy parser;
  parser.Parse(filename);
  const auto& e = parser.elements();

  RawFields f;
  f.title = e.get(anitomy::kElementAnimeTitle);
  f.group = e.get(anitomy::kElementReleaseGroup);
  f.version = e.get(anitomy::kElementReleaseVersion);
  f.resolution = e.get(anitomy::kElementVideoResolution);
  f.seasons = e.get_all(anitomy::kElementAnimeSeason);
  // "Show S2 - 03": the Python anitopy reads a trailing "S2" as the season,
  // this Anitomy leaves it in the title.
  static const std::wregex trailing_season(L"^(.*\\S)\\s+S(\\d{1,2})$",
                                           std::regex::icase);
  std::wsmatch m;
  if (f.seasons.empty() && std::regex_match(f.title, m, trailing_season)) {
    f.seasons = {m[2].str()};
    f.title = m[1].str();
  }
  f.episodes = e.get_all(anitomy::kElementEpisodeNumber);
  f.video_terms = e.get_all(anitomy::kElementVideoTerm);
  f.audio_terms = e.get_all(anitomy::kElementAudioTerm);
  return f;
}

RawFields FillFromFolder(RawFields r, const std::wstring& folder) {
  if (folder.empty()) return r;

  // anitomy swallows "S01E01-Episode Title" as the show title.
  static const std::wregex lead(L"^S(\\d{1,2})E(\\d{1,3})\\b",
                                std::regex::icase);
  std::wsmatch m;
  if (std::regex_search(r.title, m, lead)) {
    r.title.clear();
    r.seasons = {m[1].str()};
    r.episodes = {m[2].str()};
  }
  if (!r.title.empty()) return r;

  const auto from_folder = ParseRaw(BaseName(folder));
  if (from_folder.title.empty()) return r;
  r.title = from_folder.title;
  if (r.seasons.empty() && !from_folder.seasons.empty())
    r.seasons = from_folder.seasons;
  return r;
}

////////////////////////////////////////////////////////////////////////////////

namespace {

// The regex fallback used when anitomy finds no single episode.
ParsedName ParseWithPatterns(const std::wstring& filename) {
  const auto [name, ext] = SplitExt(filename);

  // clean_name: drop the [group], dots become spaces.
  static const std::wregex group(L"^\\[.*?\\]\\s*");
  auto clean = std::regex_replace(name, group, L"");
  std::replace(clean.begin(), clean.end(), L'.', L' ');
  clean = CollapseSpaces(clean);

  ParsedName out;
  out.ext = ext;
  out.title = clean;

  static const std::wregex season_episode(L"S(\\d{1,2})E(\\d{1,3})",
                                          std::regex::icase);
  static const std::wregex dash_number(L"\\s-\\s(\\d{1,3})(?:v\\d+)?(?=\\s|$)");

  std::wsmatch m;
  size_t match_start = std::wstring::npos;
  if (std::regex_search(clean, m, season_episode)) {
    out.season = ToInt(m[1].str());
    out.episode = ToInt(m[2].str());
    match_start = static_cast<size_t>(m.position(0));
  } else if (std::regex_search(clean, m, dash_number)) {
    out.episode = ToInt(m[1].str());
    match_start = static_cast<size_t>(m.position(0));
  } else {
    // (?<![A-Za-z\d])(\d{1,3})(?![A-Za-z\d]) - a 1-3 digit run that is not
    // glued to letters or other digits. Done by hand: no lookbehind in <regex>.
    const auto alnum = [](wchar_t c) {
      return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
             (c >= L'0' && c <= L'9');
    };
    for (size_t i = 0; i < clean.size();) {
      if (clean[i] < L'0' || clean[i] > L'9') { ++i; continue; }
      size_t j = i;
      while (j < clean.size() && clean[j] >= L'0' && clean[j] <= L'9') ++j;
      const bool before_ok = i == 0 || !alnum(clean[i - 1]);
      const bool after_ok = j == clean.size() || !alnum(clean[j]);
      if (j - i <= 3 && before_ok && after_ok) {
        out.episode = ToInt(clean.substr(i, j - i));
        match_start = i;
        break;
      }
      i = j;
    }
  }

  if (match_start != std::wstring::npos)
    out.title = StripChars(clean.substr(0, match_start), L"-\u2013: ", true, true);
  return out;
}

}  // namespace

ParsedName ParseFilename(const std::wstring& filename,
                         const std::wstring& folder) {
  const auto ext = SplitExt(filename).second;
  auto r = FillFromFolder(ParseRaw(filename), folder);

  ParsedName out;
  out.ext = ext;
  out.title = Strip(r.title);

  if (r.episodes.size() > 1) {  // batch such as "01-12": no single episode
    out.season = 1;
    return out;
  }
  if (!r.title.empty() && r.episodes.size() == 1 && IsDigits(r.episodes[0]) &&
      !r.episodes[0].empty()) {
    const auto season = First(r.seasons);
    const int season_num = IsDigits(season) ? ToInt(season) : 1;
    out.season = season_num;
    if (season_num == 0) return out;  // S00Exx: special, never an episode
    if (season_num > 1)
      out.title = Strip(r.title + L" Season " + std::to_wstring(season_num));
    out.episode = ToInt(r.episodes[0]);
    return out;
  }
  return ParseWithPatterns(filename);
}

////////////////////////////////////////////////////////////////////////////////

std::wstring ExtractSubgroup(const std::wstring& name) {
  static const std::wregex group(L"^(\\[.*?\\])\\s*");
  std::wsmatch m;
  return std::regex_search(name, m, group) ? m[1].str() : L"";
}

std::wstring BuildMovieName(const std::wstring& filename, const std::wstring& title,
                            const std::wstring& folder) {
  const auto ext = SplitExt(filename).second;
  const auto r = FillFromFolder(ParseRaw(filename), folder);

  std::wstring name = FolderName(title, false);
  if (!r.group.empty()) name = L"[" + r.group + L"] " + name;

  std::vector<std::wstring> video{r.resolution};
  video.insert(video.end(), r.video_terms.begin(), r.video_terms.end());
  if (const auto tags = Join(video); !tags.empty()) name += L" [" + tags + L"]";
  if (const auto tags = Join(r.audio_terms); !tags.empty()) name += L"[" + tags + L"]";
  return name + ext;
}

std::wstring BuildNewName(const std::wstring& filename,
                          const std::optional<std::wstring>& title_override,
                          const std::optional<int>& episode_override,
                          const std::wstring& folder) {
  // Already clean: regenerating could only lose information (for example
  // "2nd Season Part 2"), so leave it. Makes renaming idempotent.
  static const std::wregex clean_name(
      L"(\\[[^\\]]+\\] )?.+ - \\d{1,3}(v\\d+)?\\.\\w+");
  if (!title_override && !episode_override &&
      std::regex_match(filename, clean_name)) {
    return filename;
  }

  const auto ext = SplitExt(filename).second;
  const auto r = FillFromFolder(ParseRaw(filename), folder);
  const bool single_episode = r.episodes.size() == 1 && IsDigits(r.episodes[0]);

  if (!single_episode || r.title.empty()) {
    // anitomy cannot read e.g. "Show - S01E13v2". If we were told the real
    // title and episode (an anime-relations redirect), build the name from the
    // S01E13 pattern instead.
    if (title_override && episode_override) {
      static const std::wregex pattern(
          L"S\\d{1,2}E(\\d{1,3})(v\\d+)?(?!\\d)(?!\\.\\d)", std::regex::icase);
      std::wsmatch m;
      if (std::regex_search(filename, m, pattern)) {
        const auto group = Strip(ExtractSubgroup(filename));
        std::wstring number = std::to_wstring(*episode_override);
        if (number.size() < 2) number.insert(0, 2 - number.size(), L'0');
        std::wstring version = m[2].str();
        version = ToLowerAscii(version);
        return (group.empty() ? L"" : group + L" ") +
               FolderName(*title_override, false) + L" - " + number + version +
               ext;
      }
    }
    return filename;
  }

  std::wstring title = r.title;
  if (!title_override) {
    const auto season = First(r.seasons);
    if (IsDigits(season) && ToInt(season) > 1)
      title += L" Season " + std::to_wstring(ToInt(season));
  } else {
    title = *title_override;
  }

  std::wstring ep_text = r.episodes[0];
  if (episode_override) {
    ep_text = std::to_wstring(*episode_override);
    const size_t width = std::max<size_t>(2, r.episodes[0].size());
    if (ep_text.size() < width) ep_text.insert(0, width - ep_text.size(), L'0');
  }

  std::wstring name = FolderName(title, false) + L" - " + ep_text;
  if (!r.version.empty()) name += L"v" + r.version;
  if (!r.group.empty()) name = L"[" + r.group + L"] " + name;

  std::vector<std::wstring> video{r.resolution};
  video.insert(video.end(), r.video_terms.begin(), r.video_terms.end());
  if (const auto tags = Join(video); !tags.empty()) name += L" [" + tags + L"]";
  if (const auto tags = Join(r.audio_terms); !tags.empty())
    name += L"[" + tags + L"]";

  return name + ext;
}

}  // namespace organize
