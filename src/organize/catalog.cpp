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

#include "organize/catalog.h"

#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "organize/text.h"

namespace fs = std::filesystem;
using nlohmann::json;

namespace organize {

double Similarity(const std::wstring& guess, const Media& media) {
  const auto g = NormalizeForMatch(guess);
  std::vector<std::wstring> names{media.romaji, media.english};
  names.insert(names.end(), media.synonyms.begin(), media.synonyms.end());

  if (g.size() >= 40) {
    for (const auto& n : names) {
      if (n.empty()) continue;
      const auto norm = NormalizeForMatch(n);
      if (norm.compare(0, g.size(), g) == 0 && norm.size() >= g.size()) return 1.0;
    }
  }
  double best = 0.0;
  for (const auto& n : names) {
    if (n.empty()) continue;
    best = std::max(best, SequenceRatio(g, NormalizeForMatch(n)));
  }
  return best;
}

namespace {

std::optional<json> ReadJson(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) return std::nullopt;
  std::stringstream ss;
  ss << in.rdbuf();
  auto parsed = json::parse(ss.str(), nullptr, false);
  if (parsed.is_discarded()) return std::nullopt;
  return parsed;
}

std::wstring Str(const json& j, const char* key) {
  return j.contains(key) && j[key].is_string() ? FromUtf8(j[key].get<std::string>()) : L"";
}

std::optional<int> Int(const json& j, const char* key) {
  if (j.contains(key) && j[key].is_number_integer()) return j[key].get<int>();
  return std::nullopt;
}

Media ToMedia(const json& j) {
  Media m;
  m.id = Int(j, "id").value_or(0);
  if (j.contains("title") && j["title"].is_object()) {
    m.romaji = Str(j["title"], "romaji");
    m.english = Str(j["title"], "english");
  }
  if (j.contains("synonyms") && j["synonyms"].is_array())
    for (const auto& s : j["synonyms"])
      if (s.is_string()) m.synonyms.push_back(FromUtf8(s.get<std::string>()));
  m.season = Str(j, "season");
  m.season_year = Int(j, "seasonYear");
  m.format = Str(j, "format");
  m.episodes = Int(j, "episodes");
  m.status = Str(j, "status");
  if (j.contains("nextAiringEpisode") && j["nextAiringEpisode"].is_object())
    m.next_airing_episode = Int(j["nextAiringEpisode"], "episode");
  return m;
}

}  // namespace

bool ReplayCatalog::LoadSearchCache(const fs::path& file) {
  const auto root = ReadJson(file);
  if (!root || !root->is_object()) return false;
  for (const auto& [term, list] : root->items()) {
    if (!list.is_array()) continue;
    auto& out = searches_[FromUtf8(term)];
    for (const auto& item : list) {
      out.push_back(ToMedia(item));
      by_id_.emplace(out.back().id, out.back());  // keeps the first (richest) record
    }
  }
  return true;
}

bool ReplayCatalog::LoadMediaCache(const fs::path& file) {
  const auto root = ReadJson(file);
  if (!root || !root->is_object()) return false;
  for (const auto& [key, item] : root->items()) {
    auto m = ToMedia(item);
    if (!m.id) continue;
    auto it = by_id_.find(m.id);
    if (it == by_id_.end()) {
      by_id_[m.id] = m;
    } else {  // merge the episode info into the record that has the titles
      it->second.episodes = m.episodes;
      it->second.status = m.status;
      it->second.next_airing_episode = m.next_airing_episode;
      if (it->second.format.empty()) it->second.format = m.format;
    }
  }
  return true;
}

std::optional<std::vector<Media>> ReplayCatalog::Search(const std::wstring& term, int) {
  const auto it = searches_.find(term);
  if (it == searches_.end()) return std::nullopt;
  return it->second;
}

std::optional<Media> ReplayCatalog::ById(int id) {
  const auto it = by_id_.find(id);
  if (it == by_id_.end()) return std::nullopt;
  return it->second;
}

////////////////////////////////////////////////////////////////////////////////

namespace {

MatchCache::Entry EntryFromJson(const json& list) {
  MatchCache::Entry e;
  if (!list.is_array()) return e;
  if (list.size() > 0 && list[0].is_string()) e.title = FromUtf8(list[0].get<std::string>());
  if (list.size() > 1 && list[1].is_number_integer()) e.year = list[1].get<int>();
  if (list.size() > 2 && list[2].is_string()) e.season = FromUtf8(list[2].get<std::string>());
  if (list.size() > 3 && list[3].is_number_integer()) e.id = list[3].get<int>();
  return e;
}

json EntryToJson(const MatchCache::Entry& e) {
  return json::array({e.title ? json(ToUtf8(*e.title)) : json(nullptr),
                      e.year ? json(*e.year) : json(nullptr),
                      e.season ? json(ToUtf8(*e.season)) : json(nullptr),
                      e.id ? json(*e.id) : json(nullptr)});
}

}  // namespace

bool MatchCache::Load(const fs::path& file) {
  const auto root = ReadJson(file);
  if (!root || !root->is_object()) return false;
  for (const auto& [key, value] : root->items()) {
    if (key == "__version__") continue;
    if (key.rfind("romaji:", 0) == 0) {
      if (value.is_string()) romaji_[std::stoi(key.substr(7))] = FromUtf8(value.get<std::string>());
    } else if (key.rfind("id:", 0) == 0) {
      ids_[std::stoi(key.substr(3))] = EntryFromJson(value);
    } else if (value.is_array()) {
      entries_[FromUtf8(key)] = EntryFromJson(value);
    }
  }
  return true;
}

bool MatchCache::Save(const fs::path& file) const {
  json root = json::object();
  root["__version__"] = 2;
  for (const auto& [k, e] : entries_) root[ToUtf8(k)] = EntryToJson(e);
  for (const auto& [id, e] : ids_) root["id:" + std::to_string(id)] = EntryToJson(e);
  for (const auto& [id, t] : romaji_) root["romaji:" + std::to_string(id)] = ToUtf8(t);

  const auto temp = fs::path(file.wstring() + L".tmp");
  {
    std::ofstream out(temp, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << root.dump(2, ' ', false);
  }
  std::error_code ec;
  fs::rename(temp, file, ec);
  return !ec;
}

const MatchCache::Entry* MatchCache::Find(const std::wstring& alias) const {
  const auto it = entries_.find(alias);
  return it == entries_.end() ? nullptr : &it->second;
}
void MatchCache::Set(const std::wstring& alias, const Entry& entry) { entries_[alias] = entry; }
const MatchCache::Entry* MatchCache::FindId(int id) const {
  const auto it = ids_.find(id);
  return it == ids_.end() ? nullptr : &it->second;
}
void MatchCache::SetId(int id, const Entry& entry) { ids_[id] = entry; }
std::optional<std::wstring> MatchCache::FindRomaji(int id) const {
  const auto it = romaji_.find(id);
  if (it == romaji_.end()) return std::nullopt;
  return it->second;
}
void MatchCache::SetRomaji(int id, const std::wstring& title) { romaji_[id] = title; }

}  // namespace organize
