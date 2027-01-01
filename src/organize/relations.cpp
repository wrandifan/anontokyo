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

#include "organize/relations.h"

#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

#include "organize/text.h"

namespace organize {

namespace {

bool AllDigits(const std::wstring& s) {
  if (s.empty()) return false;
  for (const wchar_t c : s)
    if (c < L'0' || c > L'9') return false;
  return true;
}

// '14-26' -> (14, 26); '13' -> (13, 13); '171-?' -> (171, none); '?' -> invalid.
bool ParseRange(const std::wstring& text, int* start, std::optional<int>* end) {
  static const std::wregex range(L"(\\d+)(?:-(\\d+|\\?))?");
  std::wsmatch m;
  if (!std::regex_match(text, m, range)) return false;
  const auto first = ParseNumber(m[1].str());
  if (!first) return false;
  *start = *first;
  if (!m[2].matched) *end = *start;
  else if (m[2].str() == L"?") *end = std::nullopt;
  else if (const auto last = ParseNumber(m[2].str())) *end = *last;
  else return false;
  return true;
}

}  // namespace

Relations Relations::Parse(const std::wstring& text) {
  static const std::wregex rule_re(
      L"^-\\s+(\\S+)\\|(\\S+)\\|(\\S+):(\\S+)\\s+->\\s+(\\S+)\\|(\\S+)\\|(\\S+):(\\S+?)(!?)\\s*$");
  Relations relations;
  std::wstringstream lines(text);
  std::wstring line;
  while (std::getline(lines, line)) {
    std::wsmatch m;
    line = Strip(line);
    if (!std::regex_match(line, m, rule_re)) continue;

    const auto src_id = m[3].str();
    auto dst_id = m[7].str();
    if (dst_id == L"~") dst_id = src_id;
    if (!AllDigits(src_id) || !AllDigits(dst_id)) continue;

    int src_start, dst_start;
    std::optional<int> src_end, dst_end;
    if (!ParseRange(m[4].str(), &src_start, &src_end)) continue;
    if (!ParseRange(m[8].str(), &dst_start, &dst_end)) continue;

    const auto src = ParseNumber(src_id), dst = ParseNumber(dst_id);
    if (!src || !dst) continue;

    const Rule rule{src_start, src_end, *dst, dst_start};
    relations.rules_[*src].push_back(rule);
    ++relations.count_;
    if (m[9].length()) {  // "!": same numbering also valid written against the destination
      relations.rules_[rule.dst_id].push_back(rule);
      ++relations.count_;
    }
  }
  return relations;
}

Relations Relations::Load(const std::wstring& path) {
  std::ifstream in(std::filesystem::path(path), std::ios::binary);
  if (!in) return {};
  std::stringstream ss;
  ss << in.rdbuf();
  return Parse(FromUtf8(ss.str()));
}

std::pair<int, int> Relations::Redirect(int media_id, int episode) const {
  const auto found = rules_.find(media_id);
  if (found == rules_.end()) return {media_id, episode};
  for (const auto& rule : found->second) {
    if (episode >= rule.src_start && (!rule.src_end || episode <= *rule.src_end)) {
      if (rule.dst_id == media_id && rule.src_start == rule.dst_start) continue;
      return {rule.dst_id, rule.dst_start + (episode - rule.src_start)};
    }
  }
  return {media_id, episode};
}

}  // namespace organize
