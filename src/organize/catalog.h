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

// Where AniList data comes from. The organizer only talks to ICatalog, so it
// runs against the live API (AniListCatalog), against saved data (ReplayCatalog,
// used by tests and offline runs) or against a fake.

#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace organize {

struct Media {
  int id = 0;
  std::wstring romaji;
  std::wstring english;
  std::vector<std::wstring> synonyms;
  std::wstring season;                  // "WINTER".."FALL" as AniList spells it, or empty
  std::optional<int> season_year;
  std::wstring format;                  // TV, MOVIE, OVA, ...
  std::optional<int> episodes;
  std::wstring status;                  // FINISHED, RELEASING, ...
  std::optional<int> next_airing_episode;

  const std::wstring& BestTitle() const { return romaji.empty() ? english : romaji; }
};

struct Candidate {
  Media media;
  double score = 0.0;
};

// Best fuzzy ratio between `guess` and any title or synonym of `media`.
// A truncated long title (>= 40 normalized characters) that is a prefix of one
// of them scores 1.0 (see FolderName: names are capped at 100 characters).
double Similarity(const std::wstring& guess, const Media& media);

class ICatalog {
public:
  virtual ~ICatalog() = default;
  // nullopt = the lookup failed (network error, data not available);
  // an empty vector = AniList has no result.
  virtual std::optional<std::vector<Media>> Search(const std::wstring& term,
                                                   int per_page) = 0;
  virtual std::optional<Media> ById(int id) = 0;
};

// Answers from saved prototype caches: audit_cache.json (search results by
// term) and missing_cache.json (episode counts by id). Misses fail like a
// network error would.
class ReplayCatalog : public ICatalog {
public:
  bool LoadSearchCache(const std::filesystem::path& file);
  bool LoadMediaCache(const std::filesystem::path& file);

  std::optional<std::vector<Media>> Search(const std::wstring& term, int per_page) override;
  std::optional<Media> ById(int id) override;

private:
  std::map<std::wstring, std::vector<Media>> searches_;
  std::map<int, Media> by_id_;
};

// The matcher's decision cache (the prototype's anilist_cache.json): title ->
// match, "Unknown" decisions, and id -> (title, year, season) lookups.
class MatchCache {
public:
  struct Entry {
    std::optional<std::wstring> title;  // none (with no id) = decided "Unknown"
    std::optional<int> year;
    std::optional<std::wstring> season;
    std::optional<int> id;
    bool IsUnknown() const { return !title && !id; }
  };

  bool Load(const std::filesystem::path& file);  // false if missing/unreadable
  bool Save(const std::filesystem::path& file) const;

  const Entry* Find(const std::wstring& alias) const;
  void Set(const std::wstring& alias, const Entry& entry);
  const Entry* FindId(int id) const;
  void SetId(int id, const Entry& entry);
  std::optional<std::wstring> FindRomaji(int id) const;
  void SetRomaji(int id, const std::wstring& title);

private:
  bool Read(const std::filesystem::path& file);  // Load without the file lock

  // Decisions made since the last save: only these override what is on disk.
  mutable std::set<std::wstring> changed_entries_;
  mutable std::set<int> changed_ids_, changed_romaji_;

  std::map<std::wstring, Entry> entries_;   // by title/alias
  std::map<int, Entry> ids_;                // "id:<n>"
  std::map<int, std::wstring> romaji_;      // "romaji:<n>"
};

}  // namespace organize
