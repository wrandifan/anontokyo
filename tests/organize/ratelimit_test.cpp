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

#include "../third_party/doctest.h"

#include "organize/anilist_catalog.h"

using namespace organize;

TEST_CASE("Retry-After: seconds, HTTP dates and unusable values") {
  CHECK(ParseRetryAfter("20", 0) == 20);
  CHECK(ParseRetryAfter("  7", 0) == 7);
  CHECK(ParseRetryAfter("0", 0) == 0);
  CHECK(ParseRetryAfter("", 0) == 0);
  CHECK(ParseRetryAfter("soon", 0) == 0);
  // 2026-12-22 00:00:30 GMT is 30 s after 00:00:00
  const long long midnight = 1797897600;  // 2026-12-22 00:00:00 GMT
  CHECK(ParseRetryAfter("Tue, 22 Dec 2026 00:00:30 GMT", midnight) == 30);
  CHECK(ParseRetryAfter("Tue, 22 Dec 2026 00:00:30 GMT", midnight + 100) == 0);  // already past
  CHECK(ParseRetryAfter("Tue, 22 Dec 2026 05:00:00 GMT", midnight) == 3600);      // capped at an hour
}
