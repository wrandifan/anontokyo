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
#include <winhttp.h>

#include <thread>

#include "base/file.h"
#include "base/string.h"
#include "taiga/path.h"
#include "ui/dlg/dlg_main.h"
#include "ui/hato.h"

#pragma comment(lib, "winhttp.lib")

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

bool IsAniListUrl(const std::string& url) {
  const std::string scheme = "https://";
  if (url.compare(0, scheme.size(), scheme) != 0) return false;
  const auto end = url.find('/', scheme.size());
  if (end == std::string::npos) return false;
  const auto host = url.substr(scheme.size(), end - scheme.size());  // no port or user name allowed
  return host == "anilist.co" || host == "s4.anilist.co";
}

// Saves an https file of at most 5 MB. Redirects are not followed (they could leave AniList).
bool Download(const std::wstring& url, const std::wstring& path) {
  constexpr size_t kMaxSize = 5 * 1024 * 1024;
  URL_COMPONENTS parts{sizeof(parts)};
  wchar_t host[256] = L"", file[2048] = L"";
  parts.lpszHostName = host;
  parts.dwHostNameLength = 256;
  parts.lpszUrlPath = file;
  parts.dwUrlPathLength = 2048;
  if (!::WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) return false;

  std::string data;
  bool ok = false;
  const HINTERNET session = ::WinHttpOpen(L"anontokyo", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                          WINHTTP_NO_PROXY_BYPASS, 0);
  if (session) ::WinHttpSetTimeouts(session, 10000, 10000, 30000, 30000);
  const HINTERNET connection = session ? ::WinHttpConnect(session, host, parts.nPort, 0) : nullptr;
  const HINTERNET request = connection ? ::WinHttpOpenRequest(connection, L"GET", file, nullptr, WINHTTP_NO_REFERER,
                                                              WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
  if (request) {
    DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    ::WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects));
    DWORD status = 0, size = sizeof(status);
    if (::WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        ::WinHttpReceiveResponse(request, nullptr) &&
        ::WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                              WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) &&
        status == 200) {
      char buffer[16384];
      DWORD read = 0;
      while ((ok = ::WinHttpReadData(request, buffer, sizeof(buffer), &read) != FALSE) && read > 0) {
        data.append(buffer, read);
        if (data.size() > kMaxSize) { ok = false; break; }
      }
    }
    ::WinHttpCloseHandle(request);
  }
  if (connection) ::WinHttpCloseHandle(connection);
  if (session) ::WinHttpCloseHandle(session);
  return ok && !data.empty() && SaveToFile(data, path);
}

}  // namespace

base::Image* GetAvatar() {
  if (!avatar_tried) LoadFromDisk();
  return avatar_loaded ? &avatar_image : nullptr;
}

void SetAvatarUrl(const std::string& url) {
  // Only public https image URLs from AniList's CDN are fetched
  if (!IsAniListUrl(url) || downloading) return;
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
    const bool ok = Download(wide_url, temp);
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
