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

#include "ui/dlg/dlg_anime_info_page.h"

#include <windows.h>
#include <commctrl.h>
#include <shlwapi.h>

#include <filesystem>
#include <thread>

#include "base/format.h"
#include "base/gfx.h"
#include "base/string.h"
#include "media/anime_db.h"
#include "media/anime_item.h"
#include "media/anime_util.h"
#include "organize/songs.h"
#include "organize/text.h"
#include "taiga/path.h"
#include "taiga/resource.h"
#include "ui/dlg/dlg_anime_info.h"
#include "ui/hato.h"
#include "ui/tasks.h"

namespace ui {

namespace {

// The program Windows has set as the default for a file type (".webm"), or "" when there is none
// or it is just a web browser (a browser would only open the link as a page).
std::wstring DefaultPlayerFor(const std::wstring& extension) {
  wchar_t buffer[MAX_PATH] = {};
  DWORD size = MAX_PATH;
  if (FAILED(::AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, extension.c_str(), nullptr, buffer, &size)))
    return {};
  std::wstring path = buffer;
  std::wstring name = path.substr(path.find_last_of(L"\\/") + 1);
  for (auto& ch : name) ch = static_cast<wchar_t>(::towlower(ch));
  for (const wchar_t* browser : {L"chrome.exe", L"msedge.exe", L"firefox.exe", L"brave.exe", L"opera.exe", L"vivaldi.exe", L"iexplore.exe", L"explorer.exe"})
    if (name == browser) return {};
  return path;
}

}  // namespace

PageSongsInfo::~PageSongsInfo() {
  *alive_ = false;
}

void PageSongsInfo::Refresh(int anime_id) {
  if (!anime::IsValidId(anime_id))
    return;
  anime_id_ = anime_id;
  if (anime_id != loaded_id_)
    songs_.clear();
  dirty_ = true;  // the list control is created anew each time the dialog opens: fill it again
  if (::IsWindow(GetWindowHandle()) && ::IsWindowVisible(GetWindowHandle()))
    EnsureLoaded();
}

void PageSongsInfo::EnsureLoaded() {
  if (!dirty_ || loading_ || !anime::IsValidId(anime_id_))
    return;
  dirty_ = false;
  if (loaded_id_ == anime_id_)
    Fill();  // already fetched: just show it
  else
    Load(false);
}

void PageSongsInfo::Load(bool force) {
  const int id = anime_id_;
  loading_ = true;
  SetDlgItemText(IDC_STATIC_SONGS_STATUS, L"Looking up songs...");
  ui::SetTask(L"songs", L"Songs: looking up on AnisongDB");
  const std::filesystem::path cache = std::filesystem::path(taiga::GetPath(taiga::Path::Data)) / L"songs";
  const auto alive = alive_;
  std::thread([this, alive, id, force, cache]() {
    std::wstring error;
    auto result = organize::FetchSongs(id, cache, force, &error);
    ui::PostToUi([this, alive, id, result = std::move(result), error]() mutable {
      ui::EndTask(L"songs");
      if (!*alive) return;
      loading_ = false;
      if (id != anime_id_) {  // the dialog moved on to another anime
        dirty_ = true;
        EnsureLoaded();
        return;
      }
      if (!result) {
        SetDlgItemText(IDC_STATIC_SONGS_STATUS, (L"Could not load songs: " + error).c_str());
        return;
      }
      songs_ = std::move(*result);
      loaded_id_ = id;
      Fill();
    });
  }).detach();
}

void PageSongsInfo::Fill() {
  HWND list = GetDlgItem(IDC_LIST_SONGS);
  if (Header_GetItemCount(ListView_GetHeader(list)) == 0) {  // the list is created anew each time the dialog opens
    ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    const struct { const wchar_t* text; int width; } columns[] = {
        {L"Type", 70}, {L"Title", 110}, {L"Artist", 90}, {L"Composer", 80}, {L"Arranger", 70}, {L"AMQ", 35}};
    int index = 0;
    for (const auto& c : columns) {
      LVCOLUMN column = {LVCF_TEXT | LVCF_WIDTH};
      column.pszText = const_cast<wchar_t*>(c.text);
      column.cx = ScaleX(c.width);
      ListView_InsertColumn(list, index++, &column);
    }
  }
  ListView_DeleteAllItems(list);
  for (size_t i = 0; i < songs_.size(); ++i) {
    const auto& song = songs_[i];
    const auto set = [&](int column, const std::wstring& text) {
      ListView_SetItemText(list, static_cast<int>(i), column, const_cast<wchar_t*>(text.c_str()));
    };
    LVITEM item = {LVIF_TEXT};
    item.iItem = static_cast<int>(i);
    item.pszText = const_cast<wchar_t*>(song.type.c_str());
    ListView_InsertItem(list, &item);
    set(1, song.name);
    set(2, song.artist);
    set(3, song.composer);
    set(4, song.arranger);
    set(5, song.difficulty > 0 ? std::to_wstring(static_cast<int>(song.difficulty + 0.5)) + L"%" : std::wstring());
  }
  SetDlgItemText(IDC_STATIC_SONGS_STATUS,
                 songs_.empty() ? L"AnisongDB has no songs for this anime."
                                : (std::to_wstring(songs_.size()) + L" song(s). Double-click to open the audio.").c_str());
}

void PageSongsInfo::OpenSelected(bool video) {
  const int row = ListView_GetNextItem(GetDlgItem(IDC_LIST_SONGS), -1, LVNI_SELECTED);
  if (row < 0 || row >= static_cast<int>(songs_.size())) {
    SetDlgItemText(IDC_STATIC_SONGS_STATUS, L"Select a song first.");
    return;
  }
  const auto& song = songs_[row];
  const std::string& file = video ? (!song.video_hq.empty() ? song.video_hq : song.video_mq) : song.audio;
  if (file.empty()) {
    SetDlgItemText(IDC_STATIC_SONGS_STATUS, video ? L"No video file listed for this song." : L"No audio file listed for this song.");
    return;
  }
  if (!organize::IsSafeSongFile(file)) {
    SetDlgItemText(IDC_STATIC_SONGS_STATUS, L"The database lists an unusable file name for this song.");
    return;
  }
  const auto url = organize::FromUtf8(organize::SongFileUrl(file));
  if (video) {
    // The video goes to whatever player the user has set for this file type (mpv, VLC, ...);
    // most players take a web link as their argument. Without one, the browser opens it.
    const auto dot = file.find_last_of('.');
    const auto player = DefaultPlayerFor(dot == std::string::npos ? L".webm" : organize::FromUtf8(file.substr(dot)));
    if (!player.empty()) {
      const auto arguments = L"\"" + url + L"\"";
      if (reinterpret_cast<INT_PTR>(::ShellExecuteW(nullptr, L"open", player.c_str(), arguments.c_str(), nullptr, SW_SHOWNORMAL)) > 32)
        return;
    }
  }
  ::ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

BOOL PageSongsInfo::OnCommand(WPARAM wParam, LPARAM lParam) {
  switch (LOWORD(wParam)) {
    case IDC_BUTTON_SONGS_REFRESH:
      if (!loading_ && anime::IsValidId(anime_id_)) Load(true);
      return TRUE;
    case IDC_BUTTON_SONGS_AUDIO:
      OpenSelected(false);
      return TRUE;
    case IDC_BUTTON_SONGS_VIDEO:
      OpenSelected(true);
      return TRUE;
  }
  return FALSE;
}

LRESULT PageSongsInfo::OnNotify(int idCtrl, LPNMHDR pnmh) {
  if (idCtrl == IDC_LIST_SONGS && pnmh->code == NM_DBLCLK) {
    OpenSelected(false);
    return TRUE;
  }
  return 0;
}

}  // namespace ui
