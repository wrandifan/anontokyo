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

#include "organize/text.h"

#include <algorithm>
#include <map>
#include <regex>
#include <set>
#include <tuple>
#include <vector>

#include <windows.h>

namespace organize {

std::wstring FromUtf8(const std::string& s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return out;
}

std::string ToUtf8(const std::wstring& s) {
  if (s.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
  std::string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
  return out;
}

bool IsSpace(wchar_t c) {
  // The set Python's str.isspace() / str.strip() / "\s" use.
  switch (c) {
    case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D:
    case 0x1C: case 0x1D: case 0x1E: case 0x1F:
    case 0x20: case 0x85: case 0xA0: case 0x1680:
    case 0x2028: case 0x2029: case 0x202F: case 0x205F: case 0x3000:
      return true;
  }
  return c >= 0x2000 && c <= 0x200A;
}

std::wstring StripChars(const std::wstring& s, const std::wstring& chars,
                        bool left, bool right) {
  size_t begin = 0, end = s.size();
  if (left)
    while (begin < end && chars.find(s[begin]) != std::wstring::npos) ++begin;
  if (right)
    while (end > begin && chars.find(s[end - 1]) != std::wstring::npos) --end;
  return s.substr(begin, end - begin);
}

std::wstring Strip(const std::wstring& s) {
  size_t begin = 0, end = s.size();
  while (begin < end && IsSpace(s[begin])) ++begin;
  while (end > begin && IsSpace(s[end - 1])) --end;
  return s.substr(begin, end - begin);
}

std::wstring CollapseSpaces(const std::wstring& s) {
  std::wstring out;
  bool in_space = false;
  for (const wchar_t c : s) {
    if (IsSpace(c)) {
      in_space = true;
    } else {
      if (in_space) out.push_back(L' ');
      in_space = false;
      out.push_back(c);
    }
  }
  // A leading run of spaces produces one leading space above; drop it.
  return Strip(out);
}

std::wstring ToLowerAscii(std::wstring s) {
  for (auto& c : s)
    if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
  return s;
}

std::pair<std::wstring, std::wstring> SplitExt(const std::wstring& filename) {
  size_t lead = 0;
  while (lead < filename.size() && filename[lead] == L'.') ++lead;
  const auto dot = filename.rfind(L'.');
  if (dot == std::wstring::npos || dot < lead)
    return {filename, L""};
  return {filename.substr(0, dot), filename.substr(dot)};
}

bool IsVideoExt(const std::wstring& ext) {
  static const std::set<std::wstring> set{L".mkv", L".mp4", L".avi", L".m4v",
                                          L".webm"};
  return set.count(ToLowerAscii(ext)) > 0;
}

bool IsSubtitleExt(const std::wstring& ext) {
  static const std::set<std::wstring> set{L".srt", L".ass", L".ssa", L".vtt",
                                          L".sub", L".idx", L".sup"};
  return set.count(ToLowerAscii(ext)) > 0;
}

////////////////////////////////////////////////////////////////////////////////

std::wstring SanitizeName(const std::wstring& name) {
  std::wstring out = name;
  for (auto& c : out) {
    if (std::wstring(L"<>:\"/\\|?*").find(c) != std::wstring::npos) c = L' ';
  }
  return CollapseSpaces(out);
}

namespace {

bool IsDeviceName(const std::wstring& name) {
  static const std::wregex device(L"(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])( *\\.[^ ]*)?", std::regex::icase);
  return std::regex_match(name, device);
}

}  // namespace

std::optional<int> ParseNumber(const std::wstring& s) {
  if (s.empty() || s.size() > 9) return std::nullopt;
  int value = 0;
  for (const wchar_t c : s) {
    if (c < L'0' || c > L'9') return std::nullopt;
    value = value * 10 + (c - L'0');
  }
  return value;
}

int SeasonNumber(const std::wstring& title, bool loose) {
  static const std::wregex numbered(
      L"\\bseason\\s*(\\d{1,2})\\b|\\b(\\d{1,2})(?:st|nd|rd|th)\\s+season\\b|\\bS(\\d{1,2})$", std::regex::icase);
  static const std::wregex ordinal(L"\\b(second|third|fourth|fifth)\\s+season\\b", std::regex::icase);
  static const std::wregex roman(L"\\s(II|III|IV|V|VI)(?=$|\\s*:|\\s+Part\\b)");
  static const std::wregex trailing(L"\\s([2-9])(?=$|\\s*:)");
  std::wsmatch m;
  if (std::regex_search(title, m, numbered))
    for (size_t i = 1; i < m.size(); ++i)
      if (m[i].matched) return ParseNumber(m[i].str()).value_or(0);
  if (std::regex_search(title, m, ordinal)) {
    const auto word = ToLowerAscii(m[1].str());
    return word == L"second" ? 2 : word == L"third" ? 3 : word == L"fourth" ? 4 : 5;
  }
  if (std::regex_search(title, m, roman)) {
    const auto n = m[1].str();
    return n == L"II" ? 2 : n == L"III" ? 3 : n == L"IV" ? 4 : n == L"V" ? 5 : 6;
  }
  if (loose && std::regex_search(title, m, trailing)) return ParseNumber(m[1].str()).value_or(0);
  return 0;
}

std::wstring FolderName(const std::wstring& title, bool strip_dot) {
  auto name = SanitizeName(title);
  for (auto& c : name)
    if (c < 32) c = L' ';
  if (name.size() > kMaxNameLength) {
    auto cut = name.substr(0, kMaxNameLength);
    if (cut.find(L' ', 40) != std::wstring::npos) {
      const auto trimmed = StripChars(cut, L" \t\n\r\f\v", false, true);
      cut = trimmed.substr(0, trimmed.rfind(L' '));
    }
    name = StripChars(cut, L" .,;:-~", false, true);
  }
  name = StripChars(name, strip_dot ? L" ." : L" ", false, true);
  // Never a name Windows cannot create.
  if (name.empty() || name == L"." || name == L"..") return L"Untitled";
  if (IsDeviceName(name)) name += L"_";
  return name;
}

////////////////////////////////////////////////////////////////////////////////

std::wstring NormalizeForMatch(const std::wstring& s) {
  std::wstring out;
  bool pending_space = false;
  for (const wchar_t raw : s) {
    const wchar_t c = (raw >= L'A' && raw <= L'Z')
                          ? static_cast<wchar_t>(raw - L'A' + L'a')
                          : raw;
    if ((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9')) {
      if (pending_space && !out.empty()) out.push_back(L' ');
      pending_space = false;
      out.push_back(c);
    } else {
      pending_space = true;
    }
  }
  return out;
}

namespace {

// A port of difflib.SequenceMatcher with isjunk=None, autojunk=True.
class Matcher {
public:
  Matcher(const std::wstring& a, const std::wstring& b) : a_(a), b_(b) {
    for (int j = 0; j < static_cast<int>(b_.size()); ++j) b2j_[b_[j]].push_back(j);
    if (b_.size() >= 200) {  // autojunk: drop "popular" elements from the index
      const size_t ntest = b_.size() / 100 + 1;
      for (auto it = b2j_.begin(); it != b2j_.end();) {
        if (it->second.size() > ntest) it = b2j_.erase(it);
        else ++it;
      }
    }
  }

  int MatchingCharacters() {
    int total = 0;
    std::vector<std::tuple<int, int, int, int>> queue;
    queue.emplace_back(0, static_cast<int>(a_.size()), 0,
                       static_cast<int>(b_.size()));
    while (!queue.empty()) {
      const auto [alo, ahi, blo, bhi] = queue.back();
      queue.pop_back();
      const auto [i, j, k] = Longest(alo, ahi, blo, bhi);
      if (k) {
        total += k;
        if (alo < i && blo < j) queue.emplace_back(alo, i, blo, j);
        if (i + k < ahi && j + k < bhi) queue.emplace_back(i + k, ahi, j + k, bhi);
      }
    }
    return total;
  }

private:
  std::tuple<int, int, int> Longest(int alo, int ahi, int blo, int bhi) {
    int besti = alo, bestj = blo, bestsize = 0;
    std::map<int, int> j2len;
    for (int i = alo; i < ahi; ++i) {
      std::map<int, int> newj2len;
      const auto found = b2j_.find(a_[i]);
      if (found != b2j_.end()) {
        for (const int j : found->second) {
          if (j < blo) continue;
          if (j >= bhi) break;
          const auto prev = j2len.find(j - 1);
          const int k = (prev == j2len.end() ? 0 : prev->second) + 1;
          newj2len[j] = k;
          if (k > bestsize) {
            besti = i - k + 1;
            bestj = j - k + 1;
            bestsize = k;
          }
        }
      }
      j2len = std::move(newj2len);
    }
    // Extend over equal elements that autojunk removed from the index.
    while (besti > alo && bestj > blo && a_[besti - 1] == b_[bestj - 1]) {
      --besti; --bestj; ++bestsize;
    }
    while (besti + bestsize < ahi && bestj + bestsize < bhi &&
           a_[besti + bestsize] == b_[bestj + bestsize]) {
      ++bestsize;
    }
    return {besti, bestj, bestsize};
  }

  const std::wstring& a_;
  const std::wstring& b_;
  std::map<wchar_t, std::vector<int>> b2j_;
};

}  // namespace

double SequenceRatio(const std::wstring& a, const std::wstring& b) {
  const size_t length = a.size() + b.size();
  if (!length) return 1.0;
  Matcher matcher(a, b);
  return 2.0 * matcher.MatchingCharacters() / static_cast<double>(length);
}

////////////////////////////////////////////////////////////////////////////////

std::wstring VideoStem(const std::wstring& filename) {
  auto [stem, ext] = SplitExt(filename);
  if (IsSubtitleExt(ext)) {
    static const std::wregex language(L"\\.[A-Za-z]{2,3}(-[A-Za-z]{2,4})?$");
    stem = std::regex_replace(stem, language, L"");
  }
  return stem;
}

bool IsExtra(const std::wstring& filename) {
  static const std::wregex strong(
      L"\\b(NCOP|NCED)\\d*\\b|\\b(Creditless|Trailer|Teaser)\\b",
      std::regex::icase);
  static const std::wregex weak(
      L"(?:\\s-\\s|[\\[(\\s])(OP|ED|PV|CM|Preview|Menu)\\s*\\d*\\s*"
      L"(?:[\\])]|$|\\s-\\s|\\s\\[)",
      std::regex::icase);
  const auto name = SplitExt(filename).first;
  return std::regex_search(name, strong) || std::regex_search(name, weak);
}

std::wstring ExtraTitle(const std::wstring& filename) {
  static const std::wregex group(L"^\\[.*?\\]\\s*");
  static const std::wregex cut(
      L"\\s*[-\u2013:]?\\s*[\\[(]?\\b(NCOP|NCED|Creditless|Trailer|Teaser|"
      L"Preview|Menu|PV|CM|OP|ED)\\d*\\b.*$",
      std::regex::icase);
  static const std::wregex tags(L"[\\[(].*?[\\])]");

  auto name = SplitExt(filename).first;
  name = std::regex_replace(name, group, L"");
  name = std::regex_replace(name, cut, L"");
  name = std::regex_replace(name, tags, L" ");
  std::replace(name.begin(), name.end(), L'.', L' ');
  return StripChars(CollapseSpaces(name), L" -\u2013:", true, true);
}

}  // namespace organize
