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

#include <chrono>
#include <map>
#include <optional>
#include <functional>
#include <string>
#include <vector>

#include "organize/catalog.h"

namespace organize {

// Seconds to wait from a Retry-After header: delta seconds ("20") or an HTTP date. `now` is a unix
// time. 0 when the value is empty or cannot be read (the caller then backs off on its own).
int ParseRetryAfter(const std::string& value, long long now);

// Called with the wait in seconds when AniList says "slow down" (> 0) and with 0 once requests go
// through again. Lets the UI show a status row instead of sleeping silently. Any thread may call it.
void SetRateLimitNotifier(std::function<void(int)> notifier);

// The live AniList GraphQL API (https://graphql.anilist.co), through WinHTTP.
// Requests are spaced (~90/minute limit); HTTP 429 waits for Retry-After and
// retries (up to 5 times). A rate limit or network error is a failed lookup
// (nullopt), never "no result".
class AniListCatalog : public ICatalog {
public:
  AniListCatalog();
  ~AniListCatalog() override;
  AniListCatalog(const AniListCatalog&) = delete;
  AniListCatalog& operator=(const AniListCatalog&) = delete;

  std::optional<std::vector<Media>> Search(const std::wstring& term, int per_page) override;
  std::optional<Media> ById(int id) override;

  std::wstring last_error() const { return last_error_; }

  // One raw GraphQL request (a JSON body); the response body, or nullopt on failure.
  std::optional<std::string> Post(const std::string& body);

private:
  void Throttle();  // spaces requests process-wide, not per instance

  void* session_ = nullptr;
  void* connection_ = nullptr;
  std::map<int, Media> by_id_;
  std::wstring last_error_;
};

}  // namespace organize
