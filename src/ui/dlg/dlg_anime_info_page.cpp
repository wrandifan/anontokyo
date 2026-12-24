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

#include <windows/win/common_dialogs.h>

#include "ui/dark_mode.h"
#include "base/file.h"
#include "base/format.h"
#include "base/string.h"
#include "media/anime_db.h"
#include "media/anime_util.h"
#include "media/library/queue.h"
#include "organize/local_files.h"
#include "sync/anilist_ratings.h"
#include "sync/anilist_util.h"
#include "sync/sync.h"
#include "taiga/resource.h"
#include "taiga/settings.h"
#include "track/feed_filter_manager.h"
#include "track/recognition.h"
#include "ui/dlg/dlg_anime_info.h"
#include "ui/dlg/dlg_torrent.h"
#include "ui/dlg/dlg_anime_info_page.h"
#include <sstream>
#include "ui/command.h"
#include "ui/embed_subs.h"
#include "ui/hato.h"
#include "ui/dlg/dlg_input.h"
#include "ui/dlg/dlg_settings.h"
#include "ui/dlg/dlg_settings_page.h"
#include "ui/dialog.h"
#include "ui/theme.h"
#include "ui/translate.h"
#include "ui/ui.h"

namespace ui {

namespace {

// A drop-down with check boxes: lets several items be ticked before closing.
struct CheckPopup {
  std::vector<std::wstring> names;
  std::vector<bool> checked;
  HWND list = nullptr;
  bool done = false;
};

LRESULT CALLBACK CheckPopupProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  auto* popup = reinterpret_cast<CheckPopup*>(::GetWindowLongPtr(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_NCCREATE:
      ::SetWindowLongPtr(hwnd, GWLP_USERDATA,
                         reinterpret_cast<LONG_PTR>(
                             reinterpret_cast<CREATESTRUCT*>(lp)->lpCreateParams));
      break;
    case WM_ACTIVATE:
      if (popup && LOWORD(wp) == WA_INACTIVE)
        popup->done = true;
      return 0;
    case WM_NOTIFY: {
      const auto* header = reinterpret_cast<NMHDR*>(lp);
      if (!popup || header->hwndFrom != popup->list)
        break;
      if (header->code == NM_CLICK) {
        // Clicking anywhere on a row toggles it (the control handles the box)
        const auto* activate = reinterpret_cast<NMITEMACTIVATE*>(lp);
        LVHITTESTINFO ht = {};
        ht.pt = activate->ptAction;
        const int index = ListView_HitTest(popup->list, &ht);
        if (index >= 0 && !(ht.flags & LVHT_ONITEMSTATEICON))
          ListView_SetCheckState(popup->list, index, !ListView_GetCheckState(popup->list, index));
      } else if (header->code == LVN_KEYDOWN) {
        const auto* key = reinterpret_cast<NMLVKEYDOWN*>(lp);
        if (key->wVKey == VK_ESCAPE || key->wVKey == VK_RETURN)
          popup->done = true;
      }
      break;
    }
  }
  return ::DefWindowProc(hwnd, msg, wp, lp);
}

// Shows the popup below `anchor` (screen coordinates) and runs a local message
// loop until it loses focus. Returns the check states through popup.checked.
void ShowCheckPopup(HWND owner, const RECT& anchor, CheckPopup& popup) {
  static const wchar_t kClassName[] = L"AnontokyoCheckPopup";
  static bool registered = false;
  if (!registered) {
    WNDCLASSEX wc = {sizeof(wc)};
    wc.lpfnWndProc = CheckPopupProc;
    wc.hInstance = ::GetModuleHandle(nullptr);
    wc.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kClassName;
    ::RegisterClassEx(&wc);
    registered = true;
  }

  const int row_height = 20;
  const int rows = std::min<int>(static_cast<int>(popup.names.size()), 8);
  const int width = anchor.right - anchor.left;
  const int height = rows * row_height + 4;

  HWND hwnd = ::CreateWindowEx(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kClassName, L"",
                               WS_POPUP | WS_BORDER, anchor.left, anchor.bottom,
                               width, height, owner, nullptr,
                               ::GetModuleHandle(nullptr), &popup);
  if (!hwnd)
    return;

  RECT client;
  ::GetClientRect(hwnd, &client);
  popup.list = ::CreateWindowEx(0, WC_LISTVIEW, L"",
                                WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_NOCOLUMNHEADER |
                                    LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                0, 0, client.right, client.bottom, hwnd, nullptr,
                                ::GetModuleHandle(nullptr), nullptr);
  ListView_SetExtendedListViewStyle(popup.list, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT |
                                                    LVS_EX_DOUBLEBUFFER);
  LVCOLUMN column = {LVCF_WIDTH};
  column.cx = client.right - ::GetSystemMetrics(SM_CXVSCROLL);
  ListView_InsertColumn(popup.list, 0, &column);
  for (size_t i = 0; i < popup.names.size(); ++i) {
    LVITEM item = {LVIF_TEXT};
    item.iItem = static_cast<int>(i);
    item.pszText = const_cast<wchar_t*>(popup.names[i].c_str());
    ListView_InsertItem(popup.list, &item);
    ListView_SetCheckState(popup.list, static_cast<int>(i), popup.checked[i]);
  }

  ::ShowWindow(hwnd, SW_SHOW);
  ::SetForegroundWindow(hwnd);
  ::SetFocus(popup.list);

  MSG message;
  while (!popup.done && ::GetMessage(&message, nullptr, 0, 0) > 0) {
    ::TranslateMessage(&message);
    ::DispatchMessage(&message);
  }

  for (size_t i = 0; i < popup.names.size(); ++i)
    popup.checked[i] = ListView_GetCheckState(popup.list, static_cast<int>(i)) != 0;

  ::DestroyWindow(hwnd);
}

}  // namespace

PageBaseInfo::PageBaseInfo()
    : anime_id_(anime::ID_UNKNOWN), parent(nullptr) {
}

BOOL PageBaseInfo::OnClose() {
  if (parent && parent->GetMode() == AnimeDialogMode::AnimeInformation)
    parent->OnCancel();

  return TRUE;  // Disables closing via Escape key
}

BOOL PageBaseInfo::OnInitDialog() {
  // Set new font for headers
  for (int i = 0; i < 3; i++) {
    SendDlgItemMessage(IDC_STATIC_HEADER1 + i, WM_SETFONT,
                       reinterpret_cast<WPARAM>(ui::Theme.GetBoldFont()), FALSE);
  }

  return TRUE;
}

INT_PTR PageBaseInfo::DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
  switch (uMsg) {
    case WM_CTLCOLORSTATIC: {
      if (!parent->IsTabVisible() || ui::dark::Enabled()) {
        win::Dc dc = reinterpret_cast<HDC>(wParam);
        HWND hwnd_control = reinterpret_cast<HWND>(lParam);
        dc.SetBkMode(TRANSPARENT);
        dc.SetTextColor(ui::dark::SysColor(COLOR_WINDOWTEXT));
        dc.DetachDc();
        if (hwnd_control == GetDlgItem(IDC_EDIT_ANIME_ALT))
          return reinterpret_cast<INT_PTR>(Theme.GetBackgroundBrush());
        static HBRUSH page_brush = nullptr;
        static COLORREF page_color = CLR_INVALID;
        const COLORREF wanted = ui::dark::Enabled() ? ui::dark::SysColor(COLOR_3DFACE) : ui::dark::SysColor(COLOR_WINDOW);
        if (page_color != wanted) {
          if (page_brush) ::DeleteObject(page_brush);
          page_brush = ::CreateSolidBrush(wanted);
          page_color = wanted;
        }
        return reinterpret_cast<INT_PTR>(page_brush);
      }
      break;
    }
  }

  return DialogProcDefault(hwnd, uMsg, wParam, lParam);
}

void PageBaseInfo::OnPaint(HDC hdc, LPPAINTSTRUCT lpps) {
  win::Dc dc = hdc;
  win::Rect rect;

  if (!lpps)
    return;

  // Paint background
  rect.Copy(lpps->rcPaint);
  if (ui::dark::Enabled())
    dc.FillRect(rect, ui::dark::SysColor(COLOR_3DFACE));  // same colour as the labels on it
  else if (!parent->IsTabVisible())
    dc.FillRect(rect, ui::dark::SysColor(COLOR_WINDOW));

  // Paint header lines
  for (int i = 0; i < 3; i++) {
    win::Rect rect_header;
    win::Window header = GetDlgItem(IDC_STATIC_HEADER1 + i);
    header.GetWindowRect(GetWindowHandle(), &rect_header);
    rect_header.top = rect_header.bottom + 3;
    rect_header.bottom =  rect_header.top + 1;
    dc.FillRect(rect_header, ui::dark::SysColor(COLOR_ACTIVEBORDER));
    rect_header.Offset(0, 1);
    dc.FillRect(rect_header, ui::dark::SysColor(COLOR_WINDOW));
    header.SetWindowHandle(nullptr);
  }
}

void PageBaseInfo::OnSize(UINT uMsg, UINT nType, SIZE size) {
  switch (uMsg) {
    case WM_SIZE: {
      win::Rect rect;
      rect.Set(0, 0, size.cx, size.cy);
      rect.Inflate(-ScaleX(kControlMargin), -ScaleY(kControlMargin));

      // Headers
      for (int i = 0; i < 3; i++) {
        win::Rect rect_header;
        win::Window header = GetDlgItem(IDC_STATIC_HEADER1 + i);
        header.GetWindowRect(GetWindowHandle(), &rect_header);
        rect_header.right = rect.right;
        header.SetPosition(nullptr, rect_header);
        header.SetWindowHandle(nullptr);
      }

      // Redraw
      InvalidateRect();
    }
  }
}

////////////////////////////////////////////////////////////////////////////////

void PageSeriesInfo::OnSize(UINT uMsg, UINT nType, SIZE size) {
  PageBaseInfo::OnSize(uMsg, nType, size);

  switch (uMsg) {
    case WM_SIZE: {
      win::Rect rect;
      rect.Set(0, 0, size.cx, size.cy);
      rect.Inflate(-ScaleX(kControlMargin), -ScaleY(kControlMargin));

      // Synonyms
      win::Rect rect_child;
      win::Window window = GetDlgItem(IDC_EDIT_ANIME_ALT);
      window.GetWindowRect(GetWindowHandle(), &rect_child);
      rect_child.right = rect.right - ScaleX(kControlMargin);
      window.SetPosition(nullptr, rect_child);

      // Details
      window.SetWindowHandle(GetDlgItem(IDC_STATIC_ANIME_DETAILS));
      window.GetWindowRect(GetWindowHandle(), &rect_child);
      rect_child.right = rect.right - ScaleX(kControlMargin);
      window.SetPosition(nullptr, rect_child);

      // Synopsis
      window.SetWindowHandle(GetDlgItem(IDC_EDIT_ANIME_SYNOPSIS));
      window.GetWindowRect(GetWindowHandle(), &rect_child);
      rect_child.right = rect.right - ScaleX(kControlMargin);
      rect_child.bottom = rect.bottom;
      window.SetPosition(nullptr, rect_child);
      window.SetWindowHandle(nullptr);
    }
  }
}

void PageSeriesInfo::Refresh(int anime_id, bool connect) {
  if (!anime::IsValidId(anime_id))
    return;

  anime_id_ = anime_id;
  auto anime_item = anime::db.Find(anime_id_);

  // Update window title
  parent->UpdateTitle(false);

  if (!anime_item)
    return;

  // Set alternative titles
  const auto main_title = anime::GetPreferredTitle(*anime_item);
  std::vector<std::wstring> titles;
  anime::GetAllTitles(anime_id_, titles);
  titles.erase(std::remove(titles.begin(), titles.end(), main_title), titles.end());
  std::wstring text = Join(titles, L", ");
  if (text.empty())
    text = L"-";
  SetDlgItemText(IDC_EDIT_ANIME_ALT, text.c_str());

  auto genres = anime_item->GetGenres();
  const auto tags = anime_item->GetTags();
  genres.insert(genres.end(), tags.begin(), tags.end());
  const auto producers = anime::GetStudiosAndProducers(*anime_item);
  text = ui::TranslateType(anime_item->GetType()) + L"\n" +
         ui::TranslateNumber(anime_item->GetEpisodeCount(), L"Unknown") + L"\n" +
         ui::TranslateStatus(anime_item->GetAiringStatus()) + L"\n" +
         ui::TranslateDateToSeasonString(anime_item->GetDateStart()) + L"\n" +
         (genres.empty() ? L"Unknown" : Join(genres, L", ")) + L"\n" +
         (producers.empty() ? L"Unknown" : Join(producers, L", ")) + L"\n" +
         ui::TranslateScore(anime_item->GetScore());
  SetDlgItemText(IDC_STATIC_ANIME_DETAILS, text.c_str());

  // Set synopsis
  text = anime_item->GetSynopsis();
  SetDlgItemText(IDC_EDIT_ANIME_SYNOPSIS, text.c_str());

  // Get new data if necessary
  if (connect && anime::MetadataNeedsRefresh(*anime_item)) {
    parent->UpdateTitle(true);
    sync::GetMetadataById(anime_id_);
  }
}

////////////////////////////////////////////////////////////////////////////////

BOOL PageMyInfo::OnCommand(WPARAM wParam, LPARAM lParam) {
  auto anime_item = anime::db.Find(anime_id_);

  if (!anime_item)
    return FALSE;

  switch (LOWORD(wParam)) {
    // Choose custom lists (several can be ticked)
    case IDC_BUTTON_CUSTOMLISTS: {
      CheckPopup popup;
      popup.names = anime::db.custom_lists;
      for (const auto& name : custom_lists_) {
        if (std::find(popup.names.begin(), popup.names.end(), name) == popup.names.end())
          popup.names.push_back(name);  // keep lists that are no longer known
      }
      for (const auto& name : popup.names) {
        popup.checked.push_back(std::find(custom_lists_.begin(), custom_lists_.end(), name) !=
                                custom_lists_.end());
      }
      RECT anchor;
      ::GetWindowRect(GetDlgItem(IDC_BUTTON_CUSTOMLISTS), &anchor);
      ShowCheckPopup(GetWindowHandle(), anchor, popup);

      std::vector<std::wstring> result;
      for (size_t i = 0; i < popup.names.size(); ++i) {
        if (popup.checked[i])
          result.push_back(popup.names[i]);
      }
      if (result != custom_lists_) {
        custom_lists_ = std::move(result);
        custom_lists_changed_ = true;
        RefreshCustomLists();
      }
      return TRUE;
    }


    // User changed rewatching checkbox
    case IDC_CHECK_ANIME_REWATCH:
      if (HIWORD(wParam) == BN_CLICKED) {
        win::ComboBox combobox = GetDlgItem(IDC_COMBO_ANIME_STATUS);
        win::Spin spin = GetDlgItem(IDC_SPIN_ANIME_PROGRESS);
        int episode_value = 0;
        spin.GetPos32(episode_value);
        if (IsDlgButtonChecked(IDC_CHECK_ANIME_REWATCH)) {
          switch (sync::GetCurrentServiceId()) {
            case sync::ServiceId::AniList:
              combobox.SetCurSel(static_cast<int>(anime::MyStatus::Watching) - 1);
              break;
          }
          if (anime_item->GetMyStatus() == anime::MyStatus::Completed &&
              episode_value == anime_item->GetEpisodeCount())
            spin.SetPos32(0);
        } else {
          switch (sync::GetCurrentServiceId()) {
            case sync::ServiceId::AniList:
              combobox.SetCurSel(static_cast<int>(anime_item->GetMyStatus()) - 1);
              break;
          }
          if (episode_value == 0)
            spin.SetPos32(anime_item->GetMyLastWatchedEpisode());
        }
        combobox.SetWindowHandle(nullptr);
        spin.SetWindowHandle(nullptr);
        return TRUE;
      }
      break;

    // User changed status dropdown
    case IDC_COMBO_ANIME_STATUS:
      if (HIWORD(wParam) == CBN_SELENDOK) {
        // Selected "Completed"
        win::ComboBox combobox = GetDlgItem(IDC_COMBO_ANIME_STATUS);
        if (combobox.GetItemData(combobox.GetCurSel()) == static_cast<int>(anime::MyStatus::Completed))
          if (anime_item->GetMyStatus() != anime::MyStatus::Completed &&
              anime_item->GetEpisodeCount() > 0)
            SendDlgItemMessage(IDC_SPIN_ANIME_PROGRESS, UDM_SETPOS32, 0, anime_item->GetEpisodeCount());
        combobox.SetWindowHandle(nullptr);
        return TRUE;
      }
      break;
  }

  return FALSE;
}

LRESULT PageMyInfo::OnNotify(int idCtrl, LPNMHDR pnmh) {
  auto anime_item = anime::db.Find(anime_id_);

  if (!anime_item)
    return 0;

  switch (pnmh->idFrom) {
    case IDC_DATETIME_START:
      if (pnmh->code == DTN_DATETIMECHANGE)
        start_date_changed_ = true;
      break;
    case IDC_DATETIME_FINISH:
      if (pnmh->code == DTN_DATETIMECHANGE)
        finish_date_changed_ = true;
      break;

    case IDC_SPIN_ANIME_SCORE:
      if (pnmh->code == UDN_DELTAPOS) {
        const std::pair<int, int> range;
        SendDlgItemMessage(IDC_SPIN_ANIME_SCORE, UDM_GETRANGE32,
                           reinterpret_cast<WPARAM>(&range.first),
                           reinterpret_cast<LPARAM>(&range.second));
        const auto nmud = *reinterpret_cast<LPNMUPDOWN>(pnmh);
        const int proposed_value = nmud.iPos + nmud.iDelta;
        if (range.first <= proposed_value && proposed_value <= range.second) {
          const auto value = ui::TranslateMyScore(proposed_value, L"0");
          SetDlgItemText(IDC_EDIT_ANIME_SCORE, value.c_str());
        }
      }
      break;

  }

  return 0;
}

void PageMyInfo::Refresh(int anime_id) {
  if (!anime::IsValidId(anime_id))
    return;

  anime_id_ = anime_id;
  auto anime_item = anime::db.Find(anime_id_);

  if (!anime_item || !anime_item->IsInList())
    return;

  // Episodes watched
  win::Spin spin = GetDlgItem(IDC_SPIN_ANIME_PROGRESS);
  spin.SetRange32(0, anime_item->GetEpisodeCount() > 0 ? anime_item->GetEpisodeCount() : 9999);
  spin.SetPos32(anime_item->GetMyLastWatchedEpisode());
  spin.SetWindowHandle(nullptr);

  // Times rewatched
  spin.SetWindowHandle(GetDlgItem(IDC_SPIN_ANIME_REWATCHES));
  spin.SetRange32(0, 9999);
  spin.SetPos32(anime_item->GetMyRewatchedTimes());
  spin.SetWindowHandle(nullptr);

  // Rewatching
  CheckDlgButton(IDC_CHECK_ANIME_REWATCH, anime_item->GetMyRewatching());

  // Status
  win::ComboBox combobox = GetDlgItem(IDC_COMBO_ANIME_STATUS);
  if (combobox.GetCount() == 0) {
    for (const auto status : anime::kMyStatuses) {
      combobox.AddItem(ui::TranslateMyStatus(status, false).c_str(), static_cast<int>(status));
    }
  }
  combobox.SetCurSel(static_cast<int>(anime_item->GetMyStatus()) - 1);
  combobox.SetWindowHandle(nullptr);

  // Score
  combobox.SetWindowHandle(GetDlgItem(IDC_COMBO_ANIME_SCORE));
  win::Edit edit = GetDlgItem(IDC_EDIT_ANIME_SCORE);
  spin.SetWindowHandle(GetDlgItem(IDC_SPIN_ANIME_SCORE));
  if (combobox.GetCount() == 0) {
    std::vector<sync::Rating> ratings;
    std::wstring current_rating;
    int selected_item = -1;
    switch (sync::GetCurrentServiceId()) {
      case sync::ServiceId::AniList: {
        const auto rating_system = sync::anilist::GetRatingSystem();
        ratings = sync::anilist::GetMyRatings(rating_system);
        current_rating = sync::anilist::TranslateMyRating(anime_item->GetMyScore(), rating_system);
        break;
      }
    }
    for (auto it = ratings.rbegin(); it != ratings.rend(); ++it) {
      const auto& rating = *it;
      combobox.AddItem(rating.text.c_str(), rating.value);
      if (selected_item == -1 && current_rating == rating.text)
        selected_item = combobox.GetCount() - 1;
    }
    if (selected_item > -1)
      combobox.SetCurSel(selected_item);
    edit.SetText(current_rating);
    spin.SetRange32(0, anime::kUserScoreMax);
    spin.SetPos32(anime_item->GetMyScore());
    const bool use_spin_for_score_input = IsAdvancedScoreInput();
    combobox.Show(!use_spin_for_score_input ? SW_SHOWNORMAL : SW_HIDE);
    edit.Show(use_spin_for_score_input ? SW_SHOWNORMAL : SW_HIDE);
    spin.Show(use_spin_for_score_input ? SW_SHOWNORMAL : SW_HIDE);
  }
  combobox.SetWindowHandle(nullptr);
  edit.SetWindowHandle(nullptr);
  spin.SetWindowHandle(nullptr);

  // Notes
  edit.SetWindowHandle(GetDlgItem(IDC_EDIT_ANIME_NOTES));
  edit.SetCueBannerText(L"Enter your notes about this anime");
  edit.SetText(anime_item->GetMyNotes());
  edit.SetWindowHandle(nullptr);

  // Dates
  start_date_changed_ = false;
  finish_date_changed_ = false;
  auto date_format = L"yyyy-MM-dd";
  SendDlgItemMessage(IDC_DATETIME_START, DTM_SETFORMAT, 0, (LPARAM)date_format);
  SendDlgItemMessage(IDC_DATETIME_FINISH, DTM_SETFORMAT, 0, (LPARAM)date_format);
  auto set_default_systemtime = [&](int control_id, SYSTEMTIME& st) {
    SendDlgItemMessage(control_id, DTM_SETSYSTEMTIME, GDT_VALID, (LPARAM)&st);
  };
  if (anime::IsValidDate(anime_item->GetDateStart())) {
    auto stSeriesStart = static_cast<SYSTEMTIME>(anime_item->GetDateStart());
    set_default_systemtime(IDC_DATETIME_START, stSeriesStart);
    set_default_systemtime(IDC_DATETIME_FINISH, stSeriesStart);
  }
  if (anime::IsValidDate(anime_item->GetDateEnd())) {
    auto stSeriesEnd = static_cast<SYSTEMTIME>(anime_item->GetDateEnd());
    set_default_systemtime(IDC_DATETIME_FINISH, stSeriesEnd);
  }
  auto fix_systemtime = [](SYSTEMTIME& st) {
    if (!st.wMonth) st.wMonth = 1;
    if (!st.wDay) st.wDay = 1;
  };
  if (anime::IsValidDate(anime_item->GetMyDateStart())) {
    auto stMyStart = static_cast<SYSTEMTIME>(anime_item->GetMyDateStart());
    fix_systemtime(stMyStart);
    SendDlgItemMessage(IDC_DATETIME_START, DTM_SETSYSTEMTIME, GDT_VALID, (LPARAM)&stMyStart);
  } else {
    SendDlgItemMessage(IDC_DATETIME_START, DTM_SETSYSTEMTIME, GDT_NONE, 0);
  }
  if (anime::IsValidDate(anime_item->GetMyDateEnd())) {
    auto stMyFinish = static_cast<SYSTEMTIME>(anime_item->GetMyDateEnd());
    fix_systemtime(stMyFinish);
    SendDlgItemMessage(IDC_DATETIME_FINISH, DTM_SETSYSTEMTIME, GDT_VALID, (LPARAM)&stMyFinish);
  } else {
    SendDlgItemMessage(IDC_DATETIME_FINISH, DTM_SETSYSTEMTIME, GDT_NONE, 0);
  }

  // Custom lists
  custom_lists_ = anime_item->GetMyCustomLists();
  custom_lists_changed_ = false;
  RefreshCustomLists();
}

void PageMyInfo::RefreshCustomLists() {
  std::wstring text = Join(custom_lists_, L", ");
  if (text.empty())
    text = anime::db.custom_lists.empty() ? L"(no custom lists on your AniList)" : L"None";
  text += L"   \u25BE";  // drop-down arrow
  SetDlgItemText(IDC_BUTTON_CUSTOMLISTS, text.c_str());
  ::EnableWindow(GetDlgItem(IDC_BUTTON_CUSTOMLISTS),
                 !anime::db.custom_lists.empty() || !custom_lists_.empty());
}

bool PageMyInfo::Save() {
  auto anime_item = anime::db.Find(anime_id_);

  if (!anime_item)
    return false;

  // Create item
  library::QueueItem queue_item;
  queue_item.anime_id = anime_id_;
  queue_item.mode = library::QueueItemMode::Update;

  // Episodes watched
  queue_item.episode = GetDlgItemInt(IDC_EDIT_ANIME_PROGRESS);
  if (!anime::IsValidEpisodeNumber(*queue_item.episode, anime_item->GetEpisodeCount())) {
    std::wstring msg = L"Please enter a valid episode number between 0-{}."_format(
        anime_item->GetEpisodeCount());
    MessageBox(msg.c_str(), L"Episodes watched", MB_OK | MB_ICONERROR);
    return false;
  }

  // Times rewatched
  queue_item.rewatched_times = GetDlgItemInt(IDC_EDIT_ANIME_REWATCHES);

  // Rewatching
  queue_item.enable_rewatching = IsDlgButtonChecked(IDC_CHECK_ANIME_REWATCH);

  // Score
  win::ComboBox combobox = GetDlgItem(IDC_COMBO_ANIME_SCORE);
  if (!IsAdvancedScoreInput()) {
    queue_item.score = static_cast<int>(combobox.GetItemData(combobox.GetCurSel()));
  } else {
    const auto score_text = GetDlgItemText(IDC_EDIT_ANIME_SCORE);
    switch (sync::GetCurrentServiceId()) {
      case sync::ServiceId::AniList:
        switch (sync::anilist::GetRatingSystem()) {
          case sync::anilist::RatingSystem::Point_10_Decimal:
            queue_item.score = static_cast<int>(ToDouble(score_text) * 10);
            break;
        }
        break;
    }
    if (!queue_item.score)
      queue_item.score = ToInt(score_text);
  }
  combobox.SetWindowHandle(nullptr);

  // Status
  queue_item.status = static_cast<anime::MyStatus>(
      GetComboSelection(IDC_COMBO_ANIME_STATUS) + 1);

  // Notes
  queue_item.notes = GetDlgItemText(IDC_EDIT_ANIME_NOTES);

  // Start date
  if (start_date_changed_) {
    SYSTEMTIME stMyStart = {0};
    if (SendDlgItemMessage(IDC_DATETIME_START, DTM_GETSYSTEMTIME, 0,
                           reinterpret_cast<LPARAM>(&stMyStart)) == GDT_NONE) {
      queue_item.date_start = Date();
    } else {
      queue_item.date_start = Date(stMyStart.wYear, stMyStart.wMonth, stMyStart.wDay);
    }
  }
  // Finish date
  if (finish_date_changed_) {
    SYSTEMTIME stMyFinish = {0};
    if (SendDlgItemMessage(IDC_DATETIME_FINISH, DTM_GETSYSTEMTIME, 0,
                           reinterpret_cast<LPARAM>(&stMyFinish)) == GDT_NONE) {
      queue_item.date_finish = Date();
    } else {
      queue_item.date_finish = Date(stMyFinish.wYear, stMyFinish.wMonth, stMyFinish.wDay);
    }
  }

  // Custom lists
  if (custom_lists_changed_)
    queue_item.custom_lists = custom_lists_;

  // Save settings
  taiga::settings.Save();

  // Add item to queue
  library::queue.Add(queue_item);
  return true;
}

////////////////////////////////////////////////////////////////////////////////

void PageLocalInfo::FillFileList(const std::vector<organize::LocalFile>& files) {
  HWND list = GetDlgItem(IDC_LIST_LOCAL_FILES);
  ListView_DeleteAllItems(list);
  for (size_t i = 0; i < files.size(); ++i) {
    const auto& file = files[i];
    const auto set = [&](int column, const std::wstring& text) {
      ListView_SetItemText(list, static_cast<int>(i), column, const_cast<wchar_t*>(text.c_str()));
    };
    LVITEM item = {LVIF_TEXT};
    item.iItem = static_cast<int>(i);
    item.pszText = const_cast<wchar_t*>(file.episode.c_str());
    ListView_InsertItem(list, &item);
    set(1, file.group);
    set(2, file.resolution);
    set(3, file.video);
    set(4, file.audio);
    std::wstring subtitles = file.embedded_subtitles;
    if (!file.subtitles.empty()) {
      if (!subtitles.empty())
        subtitles += L" | ";
      subtitles += L"file: " + Join(file.subtitles, L", ");
    }
    set(5, subtitles.empty() ? std::wstring(L"-") : subtitles);
    set(6, ToSizeString(file.size));
  }
}

void PageLocalInfo::RefreshFiles() {
  const auto anime_item = anime::db.Find(anime_id_);
  const std::wstring folder = GetDlgItemText(IDC_EDIT_ANIME_FOLDER);

  std::vector<organize::LocalFile> files;
  const bool is_root = !folder.empty() && anime::IsLibraryRootFolder(folder);
  if (anime_item && !folder.empty() && !is_root && FolderExists(folder))
    files = organize::ScanLocalFiles(folder);

  HWND list = GetDlgItem(IDC_LIST_LOCAL_FILES);
  // The dialog (and so this list) is created anew each time it opens, while this object lives on:
  // look at the list itself, not at a flag.
  if (Header_GetItemCount(ListView_GetHeader(list)) == 0) {
    ListView_SetExtendedListViewStyle(list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    const struct {
      const wchar_t* text;
      int width;
    } columns[] = {{L"Ep", 35}, {L"Group", 80}, {L"Res", 45}, {L"Video", 80},
                   {L"Audio", 90}, {L"Subtitles", 130}, {L"Size", 65}};
    int index = 0;
    for (const auto& c : columns) {
      LVCOLUMN column = {LVCF_TEXT | LVCF_WIDTH};
      column.pszText = const_cast<wchar_t*>(c.text);
      column.cx = ScaleX(c.width);
      ListView_InsertColumn(list, index++, &column);
    }
  }
  files_ = files;
  FillFileList(files);

  // Which episodes are missing? Compared with the aired count (or the total once finished).
  std::wstring missing_text;
  missing_.clear();
  if (anime_item && !files.empty()) {
    const int total = anime_item->GetEpisodeCount();
    const int aired = anime::EstimateLastAiredEpisodeNumber(*anime_item);
    const int expected = aired > 0 ? (total > 0 ? std::min(aired, total) : aired) : total;
    if (expected > 0) {
      std::vector<std::wstring> numbers;
      for (const auto& file : files) numbers.push_back(file.episode);
      bool differs = false;
      const auto missing = organize::MissingEpisodes(numbers, expected, &differs);
      if (differs)
        missing_text = L"Episode check skipped: these files are numbered differently from AniList.";
      else if (missing.empty())
        missing_text = L"No episodes missing (1-" + std::to_wstring(expected) + L").";
      else {
        missing_ = missing;
        missing_text = L"Missing episodes: " + organize::FormatEpisodeRanges(missing) + L"  (of " + std::to_wstring(expected) + L")";
      }
    }
  }
  SetDlgItemText(IDC_STATIC_LOCAL_MISSING, missing_text.c_str());

  const bool has_files = !files.empty();
  ::ShowWindow(GetDlgItem(IDC_BUTTON_LOCAL_FETCH), has_files ? SW_SHOW : SW_HIDE);
  ::ShowWindow(GetDlgItem(IDC_BUTTON_LOCAL_EMBED), has_files ? SW_SHOW : SW_HIDE);
  ::ShowWindow(list, has_files ? SW_SHOW : SW_HIDE);
  ::ShowWindow(GetDlgItem(IDC_STATIC_LOCAL_MISSING), has_files ? SW_SHOW : SW_HIDE);
  ::ShowWindow(GetDlgItem(IDC_BUTTON_LOCAL_SEARCH_MISSING), !missing_.empty() ? SW_SHOW : SW_HIDE);
  ::ShowWindow(GetDlgItem(IDC_STATIC_LOCAL_NONE), has_files ? SW_HIDE : SW_SHOW);
  ::ShowWindow(GetDlgItem(IDC_BUTTON_MATCH_FOLDER), has_files ? SW_HIDE : SW_SHOW);
  ::ShowWindow(GetDlgItem(IDC_BUTTON_LOCAL_TORRENTS), has_files ? SW_HIDE : SW_SHOW);
  if (!has_files) {
    const wchar_t* message =
        folder.empty() ? L"No local files: this anime is not linked to a folder."
        : is_root ? L"The linked folder is the whole library, so it is not scanned. Choose the anime's own folder (Match folder...)."
        : FolderExists(folder) ? L"No video files found in the linked folder."
                               : L"The linked folder is not available (offline drive?).";
    SetDlgItemText(IDC_STATIC_LOCAL_NONE, message);
    ::RedrawWindow(GetDlgItem(IDC_BUTTON_MATCH_FOLDER), nullptr, nullptr,
                   RDW_INVALIDATE | RDW_UPDATENOW | RDW_ERASE | RDW_FRAME);
  }
}

BOOL PageLocalInfo::OnCommand(WPARAM wParam, LPARAM lParam) {
  auto anime_item = anime::db.Find(anime_id_);

  if (!anime_item)
    return FALSE;

  switch (LOWORD(wParam)) {
    // Browse anime folder
    case IDC_BUTTON_BROWSE: {
      std::wstring default_path, path;
      const auto library_folders = taiga::settings.GetLibraryFolders();
      if (!anime_item->GetFolder().empty()) {
        default_path = anime_item->GetFolder();
      } else if (!library_folders.empty()) {
        default_path = library_folders.front();
      }
      if (win::BrowseForFolder(parent->GetWindowHandle(), L"Select Anime Folder",
                               default_path, path)) {
        SetDlgItemText(IDC_EDIT_ANIME_FOLDER, path.c_str());
      }
      return TRUE;
    }

    // Nothing downloaded yet: search the torrent source for this title (the same
    // as Search > Custom RSS feed in the list's right-click menu), in the Torrents tab
    case IDC_BUTTON_LOCAL_TORRENTS: {
      ExecuteCommand(L"SearchTorrents()", 0, static_cast<LPARAM>(anime_id_));
      ::PostMessage(parent->GetWindowHandle(), WM_CLOSE, 0, 0);  // get the info window out of the way
      return TRUE;
    }

    // Some episodes are missing: search the torrent source for them. One missing episode searches
    // "<title> 07"; several search the title alone, so batches show up too.
    case IDC_BUTTON_LOCAL_SEARCH_MISSING: {
      if (missing_.empty()) return TRUE;
      ui::DlgTorrent.Search(taiga::settings.GetTorrentDiscoverySearchUrl(), anime_id_,
                            missing_.size() == 1 ? missing_.front() : 0);
      ::PostMessage(parent->GetWindowHandle(), WM_CLOSE, 0, 0);
      return TRUE;
    }

    // Open the linked folder in Explorer
    case IDC_BUTTON_LOCAL_OPEN: {
      const std::wstring folder = GetDlgItemText(IDC_EDIT_ANIME_FOLDER);
      if (folder.empty() || !FolderExists(folder)) {
        ::MessageBox(parent->GetWindowHandle(), L"This anime has no folder, or the folder is not available.",
                     L"Open folder", MB_OK | MB_ICONINFORMATION);
      } else {
        ::ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      }
      return TRUE;
    }

    // Fetch Japanese subtitles (Hato) for the files that have none
    case IDC_BUTTON_LOCAL_FETCH: {
      std::vector<std::wstring> videos;
      for (const auto& file : files_)
        if (!organize::HasJapaneseSubtitles(file))
          videos.push_back(file.path);
      if (videos.empty()) {
        ::MessageBox(parent->GetWindowHandle(), L"Every file here already has Japanese subtitles.",
                     L"Japanese subtitles", MB_OK | MB_ICONINFORMATION);
        return TRUE;
      }
      ui::FetchJapaneseSubtitles(videos, [this]() { files_dirty_ = true; RefreshFiles(); },
                                 ui::GetSubtitleGroups(anime_id_));
      return TRUE;
    }

    // Put the external .ja subtitle files into the .mkv videos
    case IDC_BUTTON_LOCAL_EMBED: {
      ui::EmbedSubtitles(files_, [this]() { files_dirty_ = true; RefreshFiles(); });
      return TRUE;
    }

    // Manually match a folder: pick it, link it, and look at what is inside
    case IDC_BUTTON_MATCH_FOLDER: {
      std::wstring default_path, path;
      const auto library_folders = taiga::settings.GetLibraryFolders();
      if (!library_folders.empty())
        default_path = library_folders.front();
      if (win::BrowseForFolder(parent->GetWindowHandle(), L"Select the folder of this anime",
                               default_path, path)) {
        SetDlgItemText(IDC_EDIT_ANIME_FOLDER, path.c_str());
        RefreshFiles();
      }
      return TRUE;
    }
  }

  return FALSE;
}

LRESULT PageLocalInfo::OnNotify(int idCtrl, LPNMHDR pnmh) {
  auto anime_item = anime::db.Find(anime_id_);

  if (!anime_item)
    return 0;

  switch (pnmh->idFrom) {
    case IDC_LINK_ANIME_SUBGROUP:
      if (pnmh->code == NM_CLICK || pnmh->code == NM_RETURN) {
        const auto current = Join(ui::GetSubtitleGroups(anime_id_), L", ");
        InputDialog dlg;
        dlg.title = anime::GetPreferredTitle(*anime_item);
        dlg.info = L"Preferred subtitle release groups on jimaku.cc, tried first (separate with commas):";
        dlg.text = current;
        dlg.Show(parent->GetWindowHandle());
        if (dlg.result == IDOK && dlg.text != current) {
          std::vector<std::wstring> groups;
          std::wstringstream stream(dlg.text);
          for (std::wstring part; std::getline(stream, part, L',');) {
            Trim(part);
            if (!part.empty()) groups.push_back(part);
          }
          ui::SetSubtitleGroups(anime_id_, groups);
          RefreshSubtitleGroups();
        }
        return TRUE;
      }
      break;

    case IDC_LINK_ANIME_FANSUB:
      switch (pnmh->code) {
        case NM_CLICK:
        case NM_RETURN: {
          // Set/change fansub group preference
          std::vector<std::wstring> groups;
          track::feed_filter_manager.GetFansubFilter(anime_id_, groups);
          if (groups.size() > 1) {
            ShowDlgSettings(kSettingsSectionTorrents, kSettingsPageTorrentsFilters);
            RefreshFansubPreference();
          } else {
            std::wstring text = Join(groups, L", ");
            InputDialog dlg;
            dlg.title = anime::GetPreferredTitle(*anime_item);
            dlg.info = L"Please enter your fansub group preference for this title:";
            dlg.text = text;
            dlg.Show(parent->GetWindowHandle());
            if (dlg.result == IDOK && dlg.text != text)
              if (track::feed_filter_manager.SetFansubFilter(anime_id_, dlg.text, L""))
                RefreshFansubPreference();
          }
          return TRUE;
        }
      }
      break;
  }

  return 0;
}

void PageLocalInfo::Refresh(int anime_id) {
  if (!anime::IsValidId(anime_id))
    return;

  anime_id_ = anime_id;
  auto anime_item = anime::db.Find(anime_id_);

  if (!anime_item || !anime_item->IsInList())
    return;

  win::Edit edit;
  // Alternative titles
  edit.SetWindowHandle(GetDlgItem(IDC_EDIT_ANIME_ALT));
  edit.SetCueBannerText(L"Enter alternative titles here, separated by a semicolon (e.g. Title 1; Title 2)");
  edit.SetText(Join(anime_item->GetUserSynonyms(), L"; "));
  edit.SetWindowHandle(nullptr);
  CheckDlgButton(IDC_CHECK_ANIME_ALT, anime_item->GetUseAlternative());

  // Folder
  edit.SetWindowHandle(GetDlgItem(IDC_EDIT_ANIME_FOLDER));
  edit.SetText(anime_item->GetFolder());
  edit.SetWindowHandle(nullptr);

  // Fansub group
  RefreshFansubPreference();
  RefreshSubtitleGroups();

  files_dirty_ = true;
  if (::IsWindowVisible(GetWindowHandle()))
    EnsureFiles();
}

void PageLocalInfo::EnsureFiles() {
  if (files_dirty_) {
    files_dirty_ = false;
    RefreshFiles();
  }
}

void PageLocalInfo::RefreshFansubPreference() {
  if (!anime::IsValidId(anime_id_))
    return;

  std::wstring text;
  std::vector<std::wstring> groups;

  if (track::feed_filter_manager.GetFansubFilter(anime_id_, groups)) {
    for (const auto& group : groups) {
      if (!text.empty())
        text += L" or ";
      text += L"\"" + group + L"\"";
    }
  } else {
    text = L"None";
  }

  text = L"Fansub group preference: " + text + L" <a href=\"#\">(Change)</a>";
  SetDlgItemText(IDC_LINK_ANIME_FANSUB, text.c_str());
}

void PageLocalInfo::RefreshSubtitleGroups() {
  if (!anime::IsValidId(anime_id_))
    return;
  const auto groups = ui::GetSubtitleGroups(anime_id_);
  const std::wstring value = groups.empty() ? std::wstring(L"None") : Join(groups, L", ");
  SetDlgItemText(IDC_LINK_ANIME_SUBGROUP,
                 (L"Japanese subtitle group preference: " + value + L" <a href=\"#\">(Change)</a>").c_str());
}

bool PageLocalInfo::Save() {
  auto anime_item = anime::db.Find(anime_id_);

  if (!anime_item)
    return false;

  // Alternative titles
  anime_item->SetUserSynonyms(GetDlgItemText(IDC_EDIT_ANIME_ALT));
  anime_item->SetUseAlternative(IsDlgButtonChecked(IDC_CHECK_ANIME_ALT) == TRUE);
  Meow.UpdateTitles(*anime_item, true);

  // Folder
  anime_item->SetFolder(GetDlgItemText(IDC_EDIT_ANIME_FOLDER));

  taiga::settings.Save();
  return true;
}

bool PageMyInfo::IsAdvancedScoreInput() const {
  switch (sync::GetCurrentServiceId()) {
    case sync::ServiceId::AniList: {
      switch (sync::anilist::GetRatingSystem()) {
        case sync::anilist::RatingSystem::Point_100:
        case sync::anilist::RatingSystem::Point_10_Decimal:
          return true;
      }
      break;
    }
  }

  return false;
}

}  // namespace ui
