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

#include "organize/anilist_catalog.h"

#include <windows.h>
#include <winhttp.h>

#include <thread>

#include <nlohmann/json.hpp>

#include "organize/text.h"

using nlohmann::json;

namespace organize {

namespace {

constexpr char kMediaFields[] =
    "id title { romaji english } synonyms season seasonYear episodes format status nextAiringEpisode { episode }";

Media ParseMedia(const json& j) {
  Media m;
  const auto str = [](const json& o, const char* k) {
    return o.contains(k) && o[k].is_string() ? FromUtf8(o[k].get<std::string>()) : std::wstring();
  };
  const auto num = [](const json& o, const char* k) -> std::optional<int> {
    if (o.contains(k) && o[k].is_number_integer()) return o[k].get<int>();
    return std::nullopt;
  };
  m.id = num(j, "id").value_or(0);
  if (j.contains("title") && j["title"].is_object()) {
    m.romaji = str(j["title"], "romaji");
    m.english = str(j["title"], "english");
  }
  if (j.contains("synonyms") && j["synonyms"].is_array())
    for (const auto& s : j["synonyms"])
      if (s.is_string()) m.synonyms.push_back(FromUtf8(s.get<std::string>()));
  m.season = str(j, "season");
  m.season_year = num(j, "seasonYear");
  m.format = str(j, "format");
  m.episodes = num(j, "episodes");
  m.status = str(j, "status");
  if (j.contains("nextAiringEpisode") && j["nextAiringEpisode"].is_object())
    m.next_airing_episode = num(j["nextAiringEpisode"], "episode");
  return m;
}

}  // namespace

AniListCatalog::AniListCatalog() {
  session_ = WinHttpOpen(L"anontokyo-library-manager/0.1", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                         WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (session_) {
    WinHttpSetTimeouts(session_, 10000, 10000, 30000, 30000);
    connection_ = WinHttpConnect(session_, L"graphql.anilist.co", INTERNET_DEFAULT_HTTPS_PORT, 0);
  }
}

AniListCatalog::~AniListCatalog() {
  if (connection_) WinHttpCloseHandle(connection_);
  if (session_) WinHttpCloseHandle(session_);
}

void AniListCatalog::Throttle() {
  const auto min_gap = std::chrono::milliseconds(800);
  const auto since = std::chrono::steady_clock::now() - last_request_;
  if (since < min_gap) std::this_thread::sleep_for(min_gap - since);
  last_request_ = std::chrono::steady_clock::now();
}

std::optional<std::string> AniListCatalog::Post(const std::string& body) {
  if (!connection_) {
    last_error_ = L"cannot open an HTTP session";
    return std::nullopt;
  }
  for (int attempt = 0; attempt < 5; ++attempt) {
    Throttle();
    HINTERNET request = WinHttpOpenRequest(connection_, L"POST", L"/", nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request) {
      last_error_ = L"cannot create the request";
      return std::nullopt;
    }
    const wchar_t headers[] = L"Content-Type: application/json\r\nAccept: application/json";
    const bool sent =
        WinHttpSendRequest(request, headers, static_cast<DWORD>(-1), const_cast<char*>(body.data()),
                           static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) &&
        WinHttpReceiveResponse(request, nullptr);
    if (!sent) {
      last_error_ = L"network error " + std::to_wstring(GetLastError());
      WinHttpCloseHandle(request);
      return std::nullopt;
    }

    DWORD status = 0, size = sizeof(status);
    WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);

    if (status == 429) {  // rate limited: wait as told, then retry; never "no result"
      wchar_t retry[32] = {};
      DWORD retry_size = sizeof(retry);
      int wait = 20;
      if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, L"Retry-After", retry, &retry_size,
                              WINHTTP_NO_HEADER_INDEX))
        wait = _wtoi(retry);
      WinHttpCloseHandle(request);
      std::this_thread::sleep_for(std::chrono::seconds(wait + 1));
      continue;
    }

    std::string response;
    DWORD available = 0;
    while (WinHttpQueryDataAvailable(request, &available) && available) {
      std::string chunk(available, '\0');
      DWORD read = 0;
      if (!WinHttpReadData(request, chunk.data(), available, &read)) break;
      response.append(chunk.data(), read);
    }
    WinHttpCloseHandle(request);
    if (status >= 200 && status < 300) return response;
    // 404 with a GraphQL body means "no such media": let the caller read it.
    if (status == 404 && !response.empty()) return response;
    last_error_ = L"HTTP " + std::to_wstring(status);
    return std::nullopt;
  }
  last_error_ = L"rate limited too many times";
  return std::nullopt;
}

std::optional<std::vector<Media>> AniListCatalog::Search(const std::wstring& term, int per_page) {
  const json body = {
      {"query", std::string("query ($search: String, $perPage: Int) { Page(perPage: $perPage) { media(search: "
                            "$search, type: ANIME) { ") + kMediaFields + " } } }"},
      {"variables", {{"search", ToUtf8(term)}, {"perPage", per_page}}}};
  const auto response = Post(body.dump());
  if (!response) return std::nullopt;

  const auto parsed = json::parse(*response, nullptr, false);
  if (parsed.is_discarded() || !parsed.contains("data") || !parsed["data"].is_object()) {
    last_error_ = L"unexpected AniList response";
    return std::nullopt;
  }
  std::vector<Media> out;
  const auto& page = parsed["data"]["Page"];
  if (page.is_object() && page.contains("media") && page["media"].is_array()) {
    for (const auto& item : page["media"]) {
      out.push_back(ParseMedia(item));
      by_id_[out.back().id] = out.back();
    }
  }
  return out;
}

std::optional<Media> AniListCatalog::ById(int id) {
  const auto cached = by_id_.find(id);
  if (cached != by_id_.end() && !cached->second.status.empty()) return cached->second;

  const json body = {
      {"query", std::string("query ($id: Int) { Media(id: $id, type: ANIME) { ") + kMediaFields + " } }"},
      {"variables", {{"id", id}}}};
  const auto response = Post(body.dump());
  if (!response) return std::nullopt;
  const auto parsed = json::parse(*response, nullptr, false);
  if (parsed.is_discarded() || !parsed.contains("data") || !parsed["data"].is_object() ||
      !parsed["data"]["Media"].is_object())
    return std::nullopt;
  auto media = ParseMedia(parsed["data"]["Media"]);
  by_id_[id] = media;
  return media;
}

}  // namespace organize
