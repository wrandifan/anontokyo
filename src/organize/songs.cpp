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

#include "organize/songs.h"

#include <windows.h>
#include <winhttp.h>

#include <chrono>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "organize/anilist_catalog.h"
#include "organize/text.h"

namespace organize {

namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

constexpr long long kCacheSeconds = 7LL * 24 * 3600;

// One HTTPS POST of a JSON body. nullopt on failure.
std::optional<std::string> PostJson(const wchar_t* host, const wchar_t* path, const std::string& body, std::wstring* error) {
  std::optional<std::string> result;
  HINTERNET session = WinHttpOpen(L"anontokyo-library-manager/0.2", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                  WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) { *error = L"cannot open an HTTP session"; return result; }
  WinHttpSetTimeouts(session, 10000, 10000, 30000, 30000);
  HINTERNET connection = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
  HINTERNET request = connection ? WinHttpOpenRequest(connection, L"POST", path, nullptr, WINHTTP_NO_REFERER,
                                                      WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
  if (request) {
    const wchar_t headers[] = L"Content-Type: application/json\r\nAccept: application/json";
    if (WinHttpSendRequest(request, headers, static_cast<DWORD>(-1), const_cast<char*>(body.data()),
                           static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) &&
        WinHttpReceiveResponse(request, nullptr)) {
      DWORD status = 0, size = sizeof(status);
      WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                          WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
      std::string response;
      DWORD available = 0;
      while (WinHttpQueryDataAvailable(request, &available) && available) {
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk.data(), available, &read)) break;
        response.append(chunk.data(), read);
      }
      if (status >= 200 && status < 300) result = std::move(response);
      else *error = L"HTTP " + std::to_wstring(status);
    } else {
      *error = L"network error " + std::to_wstring(GetLastError());
    }
    WinHttpCloseHandle(request);
  } else {
    *error = L"cannot create the request";
  }
  if (connection) WinHttpCloseHandle(connection);
  WinHttpCloseHandle(session);
  return result;
}

std::string Str(const json& j, const char* key) {
  const auto it = j.find(key);
  return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

std::vector<Song> ParseSongs(const json& array) {
  std::vector<Song> songs;
  if (!array.is_array()) return songs;
  for (const auto& s : array) {
    if (!s.is_object()) continue;
    Song song;
    song.type = FromUtf8(Str(s, "songType"));
    song.name = FromUtf8(Str(s, "songName"));
    song.artist = FromUtf8(Str(s, "songArtist"));
    song.composer = FromUtf8(Str(s, "songComposer"));
    song.arranger = FromUtf8(Str(s, "songArranger"));
    if (s.contains("songDifficulty") && s["songDifficulty"].is_number()) song.difficulty = s["songDifficulty"].get<double>();
    const auto file = [&s](const char* key) {
      auto name = Str(s, key);
      return IsSafeSongFile(name) ? name : std::string();
    };
    song.audio = file("audio");
    song.video_hq = file("HQ");
    song.video_mq = file("MQ");
    if (!song.name.empty()) songs.push_back(std::move(song));
  }
  return songs;
}

}  // namespace

bool IsSafeSongFile(const std::string& file) {
  for (const char c : file) {
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                    c == '.' || c == '_' || c == '-';
    if (!ok) return false;
  }
  const auto dot = file.find_last_of('.');
  if (dot == std::string::npos || dot == 0) return false;
  auto extension = file.substr(dot);
  for (auto& c : extension)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return extension == ".mp3" || extension == ".webm" || extension == ".mp4" || extension == ".ogg" ||
         extension == ".m4a";
}

std::string SongFileUrl(const std::string& file) {
  return "https://nawdist.animemusicquiz.com/" + file;
}

std::optional<std::vector<Song>> FetchSongs(int anilist_id, const fs::path& cache_dir, bool force, std::wstring* error) {
  std::wstring dummy;
  if (!error) error = &dummy;
  const auto cache_file = cache_dir / (std::to_wstring(anilist_id) + L".json");
  const long long now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();

  std::error_code ec;
  if (!force && fs::exists(cache_file, ec)) {
    std::ifstream in(cache_file, std::ios::binary);
    const auto cached = json::parse(in, nullptr, false);
    if (cached.is_object() && cached.contains("fetched") && cached["fetched"].is_number_integer() &&
        cached["fetched"].get<long long>() > now - kCacheSeconds)
      return ParseSongs(cached.value("songs", json::array()));
  }

  // 1. MyAnimeList id from AniList
  AniListCatalog anilist;
  const json query = {{"query", "query($id:Int){Media(id:$id){idMal}}"}, {"variables", {{"id", anilist_id}}}};
  const auto media = anilist.Post(query.dump());
  if (!media) { *error = L"AniList: " + anilist.last_error(); return std::nullopt; }
  const auto parsed = json::parse(*media, nullptr, false);
  int mal_id = 0;
  if (parsed.is_object() && parsed.contains("data") && parsed["data"].is_object() && parsed["data"].contains("Media") &&
      parsed["data"]["Media"].is_object() && parsed["data"]["Media"]["idMal"].is_number_integer())
    mal_id = parsed["data"]["Media"]["idMal"].get<int>();

  json songs = json::array();
  if (mal_id > 0) {
    // 2. songs from AnisongDB
    const json body = {{"mal_ids", {mal_id}}, {"ignore_duplicate", false}, {"opening_filter", true}, {"ending_filter", true}, {"insert_filter", true}};
    const auto response = PostJson(L"anisongdb.com", L"/api/mal_ids_request", body.dump(), error);
    if (!response) { *error = L"AnisongDB: " + *error; return std::nullopt; }
    songs = json::parse(*response, nullptr, false);
    if (!songs.is_array()) { *error = L"AnisongDB sent an unexpected answer"; return std::nullopt; }
  }

  // keep only what we show, not the whole record
  json slim = json::array();
  for (const auto& s : songs) {
    json o;
    for (const char* k : {"songType", "songName", "songArtist", "songComposer", "songArranger", "songDifficulty", "audio", "HQ", "MQ"})
      if (s.contains(k)) o[k] = s[k];
    slim.push_back(std::move(o));
  }
  fs::create_directories(cache_dir, ec);
  std::ofstream out(cache_file, std::ios::binary | std::ios::trunc);
  if (out) out << json{{"fetched", now}, {"mal_id", mal_id}, {"songs", slim}}.dump();
  return ParseSongs(slim);
}

}  // namespace organize
