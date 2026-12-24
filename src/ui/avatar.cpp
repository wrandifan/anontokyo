/*
** anontokyo, a fork of Taiga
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

#include "ui/avatar.h"

#include <windows.h>
#include <urlmon.h>

#include <thread>

#include "base/file.h"
#include "base/string.h"
#include "taiga/path.h"
#include "ui/dlg/dlg_main.h"
#include "ui/hato.h"

#pragma comment(lib, "urlmon.lib")

namespace ui {

namespace {

base::Image avatar_image;
bool avatar_loaded = false;
bool avatar_tried = false;
bool downloading = false;

std::wstring AvatarFile() { return taiga::GetPath(taiga::Path::Data) + L"avatar.jpg"; }
std::wstring UrlFile() { return taiga::GetPath(taiga::Path::Data) + L"avatar.url"; }

void LoadFromDisk() {
  avatar_tried = true;
  avatar_loaded = avatar_image.Load(AvatarFile());
}

}  // namespace

base::Image* GetAvatar() {
  if (!avatar_tried) LoadFromDisk();
  return avatar_loaded ? &avatar_image : nullptr;
}

void SetAvatarUrl(const std::string& url) {
  // Only public https image URLs from AniList's CDN are fetched
  if (url.rfind("https://", 0) != 0 || downloading) return;
  std::string saved;
  ReadFromFile(UrlFile(), saved);
  if (saved == url && FileExists(AvatarFile())) {
    if (!avatar_tried) LoadFromDisk();
    return;
  }
  downloading = true;
  const auto target = AvatarFile();
  const auto wide_url = StrToWstr(url);
  std::thread([url, target, wide_url]() {
    const auto temp = target + L".part";
    const bool ok = ::URLDownloadToFileW(nullptr, wide_url.c_str(), temp.c_str(), 0, nullptr) == S_OK;
    PostToUi([=]() {
      downloading = false;
      if (ok && ::MoveFileExW(temp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        SaveToFile(url, UrlFile());
        LoadFromDisk();
        if (DlgMain.IsWindow()) ::InvalidateRect(DlgMain.GetWindowHandle(), nullptr, TRUE);
      } else {
        ::DeleteFileW(temp.c_str());
      }
    });
  }).detach();
}

}  // namespace ui
