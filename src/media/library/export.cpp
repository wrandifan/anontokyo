/*
** Taiga
** Copyright (C) 2010-2021, Eren Okka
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

#include <algorithm>
#include <map>

#include "media/library/export.h"

#include "base/file.h"
#include "base/format.h"
#include "base/log.h"
#include "base/string.h"
#include "base/time.h"
#include "base/xml.h"
#include "media/anime_db.h"
#include "media/anime_item.h"
#include "media/anime_util.h"
#include "media/library/queue.h"
#include "taiga/settings.h"
#include "taiga/version.h"
#include "ui/translate.h"

namespace library {

bool ExportAsMarkdown(const std::wstring& path) {
  std::map<anime::MyStatus, std::vector<std::wstring>> status_lists;

  for (const auto& [id, item] : anime::db.items) {
    if (item.IsInList()) {
      status_lists[item.GetMyStatus()].push_back(L"{} ({}/{})"_format(
          anime::GetPreferredTitle(item),
          item.GetMyLastWatchedEpisode(),
          ui::TranslateNumber(item.GetEpisodeCount(), L"?")));
    }
  }

  for (auto& [status, list] : status_lists) {
    std::sort(list.begin(), list.end(),
              [](const std::wstring& a, const std::wstring& b) {
                return CompareStrings(a, b, true) < 0;
              });
  }

  std::wstring text;
  for (const auto& [status, list] : status_lists) {
    if (!text.empty())
      text += L"\r\n";
    text += L"# {}\r\n\r\n"_format(ui::TranslateMyStatus(status, true));
    for (const auto& line : list) {
      text += L"- {}\r\n"_format(line);
    }
  }

  return SaveToFile(WstrToStr(text), path, false);
}

}  // namespace library
