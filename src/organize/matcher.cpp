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

#include "organize/matcher.h"

#include <algorithm>
#include <cwctype>
#include <regex>

#include "organize/text.h"

namespace organize {

namespace {

std::vector<std::wstring> SplitWords(const std::wstring& s) {
  std::vector<std::wstring> words;
  std::wstring current;
  for (const wchar_t c : s) {
    if (IsSpace(c)) {
      if (!current.empty()) words.push_back(std::move(current));
      current.clear();
    } else {
      current.push_back(c);
    }
  }
  if (!current.empty()) words.push_back(std::move(current));
  return words;
}

std::wstring Lower(std::wstring s) {
  for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
  return s;
}

bool IsExactName(const std::wstring& normalized, const Media& media) {
  std::vector<std::wstring> names{media.romaji, media.english};
  names.insert(names.end(), media.synonyms.begin(), media.synonyms.end());
  return std::any_of(names.begin(), names.end(),
                     [&](const std::wstring& n) { return !n.empty() && NormalizeForMatch(n) == normalized; });
}

}  // namespace

bool HasSeason(const Media& media, int season) {
  std::vector<std::wstring> names{media.romaji, media.english};
  names.insert(names.end(), media.synonyms.begin(), media.synonyms.end());
  return std::any_of(names.begin(), names.end(),
                     [&](const std::wstring& n) { return SeasonNumber(n, true) == season; });
}

std::vector<std::wstring> SearchVariants(const std::wstring& title) {
  std::vector<std::wstring> out;
  std::set<std::wstring> seen;
  const auto add = [&](const std::wstring& raw) {
    const auto q = CollapseSpaces(raw);
    if (!q.empty() && seen.insert(Lower(q)).second) out.push_back(q);
  };

  add(title);
  auto respelled = std::regex_replace(title, std::wregex(L"\\bdewa\\b", std::regex::icase), L"de wa");
  respelled = std::regex_replace(respelled, std::wregex(L"\\bniwa\\b", std::regex::icase), L"ni wa");
  respelled = std::regex_replace(respelled, std::wregex(L"\\btowa\\b", std::regex::icase), L"to wa");
  add(respelled);

  const auto words = SplitWords(respelled);
  for (size_t n = words.size(); n-- > 1;) {  // drop trailing words, down to one
    std::wstring joined;
    for (size_t i = 0; i < n; ++i) joined += (i ? L" " : L"") + words[i];
    add(joined);
  }
  return out;
}

std::optional<std::vector<Candidate>> Matcher::SearchWithFallback(
    const std::wstring& title, int per_page) {
  for (const auto& query : SearchVariants(title)) {
    auto found = catalog_.Search(query, per_page);
    if (!found) return std::nullopt;
    if (found->empty()) continue;

    std::vector<Candidate> candidates;
    for (auto& media : *found) {
      const double score = Similarity(title, media);
      candidates.push_back({std::move(media), score});
    }
    return candidates;
  }
  return std::vector<Candidate>{};
}

MatchOutcome Matcher::Match(const std::wstring& title) {
  MatchOutcome out;

  if (const auto* cached = cache_.Find(title)) {
    out.kind = cached->IsUnknown() ? MatchOutcome::Kind::Unknown : MatchOutcome::Kind::Matched;
    out.entry = *cached;
    return out;
  }
  if (reviewed_.count(title)) {
    out.kind = MatchOutcome::Kind::Review;
    return out;
  }

  auto candidates = SearchWithFallback(title);
  if (!candidates) {
    out.kind = MatchOutcome::Kind::Failed;
    return out;
  }

  // First best-scoring candidate (AniList order breaks ties). A guess that names a later season only
  // accepts a title that names the same one.
  const int season = SeasonNumber(title);
  const Candidate* best = nullptr;
  for (const auto& c : *candidates) {
    if (season > 1 && !HasSeason(c.media, season)) continue;
    if (!best || c.score > best->score) best = &c;
  }

  // The long-title prefix rule scores every show that starts with the guess 1.0 (a show and its
  // sequels): without an exact name, that is not something to pick from.
  const auto normalized = NormalizeForMatch(title);
  if (best && best->score >= 1.0 && normalized.size() >= 40) {
    const Candidate* exact = nullptr;
    std::set<int> tied;
    for (const auto& c : *candidates) {
      if (c.score < 1.0 || (season > 1 && !HasSeason(c.media, season))) continue;
      tied.insert(c.media.id);
      if (!exact && IsExactName(normalized, c.media)) exact = &c;
    }
    if (exact) best = exact;
    else if (tied.size() > 1) best = nullptr;
  }

  if (!best || best->score < kAutoAcceptScore) {
    std::stable_sort(candidates->begin(), candidates->end(),
                     [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
    reviewed_.insert(title);
    out.kind = MatchOutcome::Kind::Review;
    out.candidates = std::move(*candidates);
    return out;
  }

  DecideMatch(title, best->media);
  out.kind = MatchOutcome::Kind::Matched;
  out.entry = *cache_.Find(title);
  return out;
}

void Matcher::DecideMatch(const std::wstring& title, const Media& media) {
  MatchCache::Entry entry;
  entry.title = media.BestTitle();
  entry.year = media.season_year;
  if (!media.season.empty()) entry.season = media.season;
  entry.id = media.id;
  for (const auto& alias : {title, media.romaji, media.english})
    if (!alias.empty()) cache_.Set(alias, entry);
}

void Matcher::DecideUnknown(const std::wstring& title) {
  cache_.Set(title, MatchCache::Entry{});
}

std::optional<MatchCache::Entry> Matcher::MediaById(int id) {
  if (const auto* cached = cache_.FindId(id)) return *cached;
  const auto media = catalog_.ById(id);
  if (!media) return std::nullopt;

  MatchCache::Entry entry;
  entry.title = media->BestTitle();
  entry.year = media->season_year;
  if (!media->season.empty()) entry.season = media->season;
  entry.id = media->id;
  cache_.SetId(id, entry);
  return entry;
}

std::wstring Matcher::RomajiTitle(int id, const std::wstring& fallback) {
  if (const auto cached = cache_.FindRomaji(id)) return cached->empty() ? fallback : *cached;
  const auto media = catalog_.ById(id);
  if (!media) return fallback;
  const auto title = media->BestTitle();
  if (!title.empty()) cache_.SetRomaji(id, title);
  return title.empty() ? fallback : title;
}

}  // namespace organize
