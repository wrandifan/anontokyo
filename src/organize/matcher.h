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

// Title -> AniList entry, with the rules from docs/LIBRARY-RULES.md ("Matching"):
// respelled and shortened search variants, fuzzy scoring against the original
// guess, auto-accept at >= 0.85, and a decision cache. A questionable match is
// never decided here: it comes back as Review with its candidates, for the
// Review tab.

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "organize/catalog.h"

namespace organize {

inline constexpr double kAutoAcceptScore = 0.85;

// Queries to try, in order: as typed, common romanization respellings
// (dewa -> de wa, niwa -> ni wa, towa -> to wa), then shorter prefixes.
std::vector<std::wstring> SearchVariants(const std::wstring& title);

// True when one of the titles or synonyms names this season.
bool HasSeason(const Media& media, int season);

struct MatchOutcome {
  enum class Kind {
    Matched,  // `entry` is the show
    Unknown,  // decided earlier (or by the user) that AniList cannot identify it
    Review,   // questionable or no match: needs a decision; see `candidates`
    Failed    // lookup failed (network); nothing was decided or cached
  };
  Kind kind = Kind::Failed;
  MatchCache::Entry entry;
  std::vector<Candidate> candidates;  // best first, scored against the guess
};

class Matcher {
public:
  Matcher(ICatalog& catalog, MatchCache& cache) : catalog_(catalog), cache_(cache) {}

  // search_with_fallback: first variant with any result. nullopt on failure.
  // Scores are computed against `title` (the original guess).
  std::optional<std::vector<Candidate>> SearchWithFallback(const std::wstring& title,
                                                           int per_page = 8);

  MatchOutcome Match(const std::wstring& title);

  // (romaji title, year, season, id) for an AniList id; cached.
  std::optional<MatchCache::Entry> MediaById(int id);
  // Full AniList record (format, episodes...) for an id. nullopt if unavailable.
  std::optional<Media> MediaInfo(int id) { return catalog_.ById(id); }
  // Romaji title for an id (used for file names); `fallback` when unknown.
  std::wstring RomajiTitle(int id, const std::wstring& fallback);

  // Records a decision made in the Review tab. Unknown is cached; Skip is not.
  void DecideMatch(const std::wstring& title, const Media& media);
  void DecideUnknown(const std::wstring& title);

private:
  ICatalog& catalog_;
  MatchCache& cache_;
  std::set<std::wstring> reviewed_;  // titles already sent to Review this run
};

}  // namespace organize
