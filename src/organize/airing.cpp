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

#include "organize/airing.h"

#include <set>
#include <utility>

#include <nlohmann/json.hpp>

#include "organize/anilist_catalog.h"
#include "organize/text.h"

namespace organize {

namespace {

constexpr char kQuery[] =
    "query($from:Int,$to:Int,$page:Int){Page(page:$page,perPage:50){pageInfo{hasNextPage}"
    "airingSchedules(airingAt_greater:$from,airingAt_lesser:$to,sort:TIME){airingAt episode "
    "media{id format countryOfOrigin isAdult title{romaji english} coverImage{medium}}}}}";

// Null or a value of another type reads as zero / false.
long long Number(const nlohmann::json& object, const char* key) {
  return object.contains(key) && object[key].is_number_integer() ? object[key].get<long long>() : 0;
}

bool Flag(const nlohmann::json& object, const char* key) {
  return object.contains(key) && object[key].is_boolean() && object[key].get<bool>();
}

}  // namespace

std::optional<std::vector<Airing>> FetchAiring(long long from, long long to,
                                               const std::function<void(int)>& progress,
                                               std::wstring* error) {
  using nlohmann::json;
  AniListCatalog catalog;
  std::vector<Airing> result;
  std::set<std::pair<int, int>> seen;

  for (int page = 1; page <= 40; ++page) {
    if (progress) progress(page);
    const json body = {{"query", kQuery}, {"variables", {{"from", from}, {"to", to}, {"page", page}}}};
    const auto response = catalog.Post(body.dump());
    if (!response) {
      if (error) *error = catalog.last_error();
      return std::nullopt;
    }
    json j = json::parse(*response, nullptr, false);
    if (j.is_discarded() || !j.contains("data") || !j["data"].is_object() || !j["data"].contains("Page") ||
        !j["data"]["Page"].is_object() || !j["data"]["Page"].contains("airingSchedules") ||
        !j["data"]["Page"]["airingSchedules"].is_array()) {
      if (error) *error = L"unexpected answer from AniList";
      return std::nullopt;
    }
    const auto& data = j["data"]["Page"];
    for (const auto& item : data["airingSchedules"]) {
      if (!item.is_object() || !item.contains("media")) continue;
      const auto& media = item["media"];
      if (!media.is_object() || Flag(media, "isAdult")) continue;
      Airing a;
      a.media_id = static_cast<int>(Number(media, "id"));
      a.episode = static_cast<int>(Number(item, "episode"));
      a.airing_at = Number(item, "airingAt");
      if (!a.media_id || !seen.insert({a.media_id, a.episode}).second) continue;
      if (media.contains("title") && media["title"].is_object()) {
        const auto& t = media["title"];
        if (t.contains("romaji") && t["romaji"].is_string()) a.title_romaji = FromUtf8(t["romaji"].get<std::string>());
        if (t.contains("english") && t["english"].is_string()) a.title_english = FromUtf8(t["english"].get<std::string>());
      }
      if (media.contains("format") && media["format"].is_string()) a.format = media["format"].get<std::string>();
      if (media.contains("countryOfOrigin") && media["countryOfOrigin"].is_string())
        a.country = media["countryOfOrigin"].get<std::string>();
      if (media.contains("coverImage") && media["coverImage"].is_object() && media["coverImage"].contains("medium") &&
          media["coverImage"]["medium"].is_string())
        a.cover_url = media["coverImage"]["medium"].get<std::string>();
      result.push_back(std::move(a));
    }
    if (!data.contains("pageInfo") || !data["pageInfo"].is_object() || !Flag(data["pageInfo"], "hasNextPage")) break;
  }
  return result;
}

}  // namespace organize
