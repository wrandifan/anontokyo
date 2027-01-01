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

#include <windows/win/task_dialog.h>

#include <windowsx.h>

#include "ui/dark_mode.h"
#include "taiga/path.h"
#include "base/file.h"
#include "base/process.h"
#include "base/string.h"
#include "media/anime.h"
#include "media/anime_db.h"
#include "media/anime_util.h"
#include "media/anime_season_db.h"
#include "media/library/queue.h"
#include "ui/resource.h"
#include "sync/service.h"
#include "sync/sync.h"
#include "taiga/announce.h"
#include "taiga/app.h"
#include "taiga/config.h"
#include "taiga/resource.h"
#include "base/format.h"
#include "ui/tasks.h"
#include "ui/hato.h"
#include "organize/anilist_catalog.h"
#include "taiga/script.h"
#include "taiga/settings.h"
#include "taiga/stats.h"
#include "taiga/timer.h"
#include "track/episode_util.h"
#include "track/media.h"
#include "track/monitor.h"
#include "track/feed_aggregator.h"
#include "track/play.h"
#include "track/recognition.h"
#include "track/scanner.h"
#include "ui/dialog.h"
#include "ui/dlg/dlg_anime_info.h"
#include "ui/dlg/dlg_anime_list.h"
#include "ui/dlg/dlg_history.h"
#include "ui/dlg/dlg_review.h"
#include "ui/dlg/dlg_organize.h"
#include "ui/dlg/dlg_schedule.h"
#include "ui/dlg/dlg_home.h"
#include "ui/dlg/dlg_library.h"
#include "ui/dlg/dlg_anime_page.h"
#include "ui/dlg/dlg_main.h"
#include "ui/avatar.h"
#include "ui/dlg/dlg_search.h"
#include "ui/dlg/dlg_season.h"
#include "ui/dlg/dlg_settings.h"
#include "ui/dlg/dlg_stats.h"
#include "ui/dlg/dlg_torrent.h"
#include "ui/dlg/dlg_update.h"
#include "ui/command.h"
#include "ui/menu.h"
#include "ui/theme.h"
#include "ui/ui.h"

namespace ui {

MainDialog DlgMain;

MainDialog::MainDialog() {
  navigation.parent = this;
  search_bar.parent = this;

  RegisterDlgClass(L"AnontokyoMainW");
}

// The sidebar tree scrolls with the wheel and keys, but never shows its own scroll bar: the bar used to
// take 17 px from the icon-only rail and push the icons off centre.
static void SetSidebarTooltips(HWND tree, bool on);

static LRESULT CALLBACK SidebarTreeProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR) {
  if (message == WM_NCCALCSIZE || message == WM_NCPAINT || message == WM_SIZE) {
    LONG style = ::GetWindowLongW(hwnd, GWL_STYLE);
    if (style & WS_VSCROLL) ::SetWindowLongW(hwnd, GWL_STYLE, style & ~WS_VSCROLL);
  }
  const LRESULT result = ::DefSubclassProc(hwnd, message, wparam, lparam);
  if (message == WM_NCCALCSIZE || message == WM_SIZE || message == TVM_INSERTITEM || message == TVM_DELETEITEM ||
      message == TVM_EXPAND || message == WM_MOUSEWHEEL || message == WM_VSCROLL) {
    LONG style = ::GetWindowLongW(hwnd, GWL_STYLE);
    if (style & WS_VSCROLL) {
      ::ShowScrollBar(hwnd, SB_VERT, FALSE);
      ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
  }
  return result;
}

BOOL MainDialog::OnInitDialog() {
  // Initialize window properties
  SetIconLarge(IDI_MAIN);
  SetIconSmall(IDI_MAIN);
  SetSizeMin(320, 240);
  SetSnapGap(10);

  // Create default brushes and fonts
  ui::Theme.CreateBrushes();
  const HDC dc = GetDC();
  ui::Theme.CreateFonts(dc);
  ::ReleaseDC(GetWindowHandle(), dc);

  // Create controls
  CreateDialogControls();

  // Pipeline: organize new files by itself, if the user turned that on
  // AniList asked us to slow down: show it in the task panel instead of waiting silently
  organize::SetRateLimitNotifier([](int seconds) {
    PostToUi([seconds]() {
      if (seconds > 0) SetTask(L"anilist", L"AniList rate limit: waiting {} s before retrying"_format(seconds));
      else EndTask(L"anilist");
    });
  });
  ui::StartAutomation();

  // Start process timer
  taiga::timers.Initialize();

  // Add icon to taskbar
  taskbar.Create(GetWindowHandle(), kAppSysTrayId, nullptr, TAIGA_APP_NAME);

  ChangeStatus();
  UpdateTip();
  UpdateTitle();

  // Refresh menus
  ui::Menus.UpdateAll();

  // Apply startup settings
  if (taiga::settings.GetSyncAutoOnStart()) {
    sync::Synchronize();
  }
  // Shows linked to the library folder itself (a stray file in the root did that) make every scan
  // list the whole library. Unlink them; one full scan links them again by folder name.
  const int unlinked = anime::ClearLibraryRootFolders();
  if (unlinked > 0) {
    ui::ChangeStatusText(L"Re-linking {} anime that pointed at the library folder..."_format(unlinked));
    ScanAvailableEpisodes(true);
    ui::ClearStatusText();
  } else {
    // Link shows to their folders (cheap: folder names only), then count the episodes on disk
    LinkLibraryFoldersAsync();
  }

  // Select default content page
  navigation.SetCurrentPage(kSidebarItemHome);

  // Display window
  InitWindowPosition();

  if (!sync::IsUserAccountAvailable()) {
    win::TaskDialog dlg(TAIGA_APP_NAME, TD_ICON_INFORMATION);
    dlg.SetMainInstruction(L"Welcome to anontokyo!");
    dlg.SetContent(L"Would you like set up your account now?");
    dlg.AddButton(L"Yes", IDYES);
    dlg.AddButton(L"No", IDNO);
    dlg.Show(GetWindowHandle());
    if (dlg.GetSelectedButtonID() == IDYES)
      ShowDlgSettings(kSettingsSectionServices, kSettingsPageServicesMain);
  }
  if (taiga::settings.GetLibraryWatchFolders()) {
    track::monitor.SetWindowHandle(GetWindowHandle());
    track::monitor.Enable();
  }

  return TRUE;
}

void MainDialog::CreateDialogControls() {
  // Create rebar
  rebar.Attach(GetDlgItem(IDC_REBAR_MAIN));
  // Create menu toolbar
  toolbar_menu.Attach(GetDlgItem(IDC_TOOLBAR_MENU));
  toolbar_menu.SetImageList(nullptr, 0, 0);
  // Create main toolbar
  toolbar_main.Attach(GetDlgItem(IDC_TOOLBAR_MAIN));
  toolbar_main.SetImageList(ui::Theme.GetImageList24().GetHandle(), ScaleX(24), ScaleY(24));
  toolbar_main.SendMessage(TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_DRAWDDARROWS | TBSTYLE_EX_MIXEDBUTTONS);
  toolbar_main.SendMessage(TB_SETBUTTONSIZE, 0, MAKELPARAM(ScaleX(24), ScaleY(24)));
  // Create search toolbar
  toolbar_search.Attach(GetDlgItem(IDC_TOOLBAR_SEARCH));
  toolbar_search.SetImageList(nullptr, 0, 0);
  toolbar_search.SendMessage(TB_SETEXTENDEDSTYLE, 0, TBSTYLE_EX_DRAWDDARROWS | TBSTYLE_EX_MIXEDBUTTONS);
  toolbar_search.SendMessage(TB_SETBUTTONSIZE, 0, MAKELPARAM(ScaleX(24), ScaleY(24)));
  // Create search text
  edit.Attach(GetDlgItem(IDC_EDIT_SEARCH));
  edit.SetCueBannerText(L"Search list");
  edit.SetMargins(ScaleX(2), ScaleX(16));
  edit.SetParent(toolbar_search.GetWindowHandle());
  win::Rect rcEditWindow; edit.GetWindowRect(&rcEditWindow);
  win::Rect rcToolbar; toolbar_search.GetClientRect(&rcToolbar);
  rcEditWindow.bottom = rcEditWindow.top + ScaleY(22);
  int edit_y = (ScaleY(24) - rcEditWindow.Height()) / 2;
  edit.SetPosition(nullptr, 0, edit_y, rcEditWindow.Width(), rcEditWindow.Height(),
                   SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOZORDER);
  // Create cancel search button
  cancel_button.Attach(GetDlgItem(IDC_BUTTON_CANCELSEARCH));
  cancel_button.SetParent(edit.GetWindowHandle());
  win::Rect rcEdit;
  edit.GetClientRect(&rcEdit);
  win::Rect rcButton;
  rcButton.left = rcEdit.right - ScaleX(16);
  rcButton.top = static_cast<LONG>(std::floor((rcEdit.Height() - ScaleY(16)) / 2.0));
  rcButton.right = rcButton.left + ScaleX(16);
  rcButton.bottom = rcButton.top + ScaleY(16);
  cancel_button.SetPosition(nullptr, rcButton);
  LoadSidebarState();
  // Create treeview control
  treeview.Attach(GetDlgItem(IDC_TREE_MAIN));
  treeview.SendMessage(TVM_SETBKCOLOR, 0, ui::dark::SysColor(COLOR_3DFACE));
  treeview.SetImageList(ui::Theme.GetImageList16().GetHandle());
  treeview.SetItemHeight(sidebar_collapsed_ ? ScaleY(26) : ScaleY(28));
  treeview.SetTheme();
  ::SetWindowSubclass(treeview.GetWindowHandle(), SidebarTreeProc, 1, 0);
  SetSidebarTooltips(treeview.GetWindowHandle(), sidebar_collapsed_);
  if (taiga::settings.GetAppOptionHideSidebar()) {
    treeview.Hide();
  }
  // Create status bar
  statusbar.Attach(GetDlgItem(IDC_STATUSBAR_MAIN));
  statusbar.SetImageList(ui::Theme.GetImageList16().GetHandle());
  statusbar.InsertPart(-1, 0, 0, ScaleX(900), nullptr, nullptr);
  statusbar.InsertPart(ui::kIcon16_Clock, 0, 0, ScaleX(32), nullptr, nullptr);
  statusbar.InsertPart(ui::kIcon16_Cross, 0, 0, ScaleX(32), nullptr, nullptr);

  // Insert treeview items
  // Now Playing has no row: the card at the bottom (and the menu) open it while something plays.
  // The slots stay so that hti is indexed by the sidebar enum.
  treeview.hti.push_back(nullptr);
  treeview.hti.push_back(nullptr);
  treeview.hti.push_back(treeview.InsertItem(L"Home", ui::kIcon16_Home, kSidebarItemHome, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"Anime List", ui::kIcon16_DocumentA, kSidebarItemAnimeList, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"History", ui::kIcon16_Clock, kSidebarItemHistory, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"Statistics", ui::kIcon16_Chart, kSidebarItemStats, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"Review", ui::kIcon16_Details, kSidebarItemReview, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"Library", ui::kIcon16_Folder, kSidebarItemLibrary, nullptr));
  treeview.hti.push_back(treeview.InsertItem(nullptr, -1, kSidebarItemSeparator2, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"Search", ui::kIcon16_Search, kSidebarItemSearch, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"Seasons", ui::kIcon16_Calendar, kSidebarItemSeasons, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"Schedule", ui::kIcon16_Clock, kSidebarItemSchedule, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"Torrents", ui::kIcon16_Feed, kSidebarItemFeeds, nullptr));
  treeview.hti.push_back(treeview.InsertItem(nullptr, -1, kSidebarItemSeparator3, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"Sync list", ui::kIcon16_Refresh, kSidebarActionSync, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"Library folders", ui::kIcon16_Folder, kSidebarActionFolders, nullptr));
  treeview.hti.push_back(treeview.InsertItem(L"Settings", ui::kIcon16_Settings, kSidebarActionSettings, nullptr));
  RefreshLibraryRows();
  if (library::queue.GetItemCount() > 0) {
    treeview.RefreshHistoryCounter();
  }

  // Insert menu toolbar buttons
  BYTE fsState = TBSTATE_ENABLED;
  BYTE fsStyle0 = BTNS_AUTOSIZE | BTNS_DROPDOWN | BTNS_SHOWTEXT;
  toolbar_menu.InsertButton(0, I_IMAGENONE, 100, fsState, fsStyle0, 0, L"  &File", nullptr);
  toolbar_menu.InsertButton(1, I_IMAGENONE, 101, fsState, fsStyle0, 0, L"  &Services", nullptr);
  toolbar_menu.InsertButton(2, I_IMAGENONE, 102, fsState, fsStyle0, 0, L"  &Tools", nullptr);
  toolbar_menu.InsertButton(3, I_IMAGENONE, 103, fsState, fsStyle0, 0, L"  &View", nullptr);
  toolbar_menu.InsertButton(4, I_IMAGENONE, 104, fsState, fsStyle0, 0, L"  &Help", nullptr);
  // Insert main toolbar buttons
  BYTE fsStyle1 = BTNS_AUTOSIZE;
  BYTE fsStyle2 = BTNS_AUTOSIZE | BTNS_WHOLEDROPDOWN;
  std::wstring tooltip = L"Synchronize list with " + sync::GetCurrentServiceName();
  toolbar_main.InsertButton(0, ui::kIcon24_Sync, kToolbarButtonSync,
                            fsState, fsStyle1, 0, nullptr, tooltip.c_str());
  toolbar_main.InsertButton(1, 0, 0, 0, BTNS_SEP, 0, nullptr, nullptr);
  toolbar_main.InsertButton(2, ui::kIcon24_Folders, kToolbarButtonFolders,
                            fsState, fsStyle2, 2, nullptr, L"Library folders");
  toolbar_main.InsertButton(3, 0, 0, 0, BTNS_SEP, 0, nullptr, nullptr);
  toolbar_main.InsertButton(4, ui::kIcon24_Settings, kToolbarButtonSettings,
                            fsState, fsStyle1, 5, nullptr, L"Change program settings");
#ifdef _DEBUG
  toolbar_main.InsertButton(6, 0, 0, 0, BTNS_SEP, 0, nullptr, nullptr);
  toolbar_main.InsertButton(7, ui::kIcon24_About, kToolbarButtonDebug,
                            fsState, fsStyle1, 7, nullptr, L"Debug");
#endif

  // Insert rebar bands
  UINT fMask = RBBIM_CHILD | RBBIM_CHILDSIZE | RBBIM_HEADERSIZE | RBBIM_SIZE | RBBIM_STYLE;
  UINT fStyle = RBBS_NOGRIPPER;
  rebar.InsertBand(toolbar_menu.GetWindowHandle(),
    ScaleX(300),
    -2, 0, 0, 0, 0, 0,
    HIWORD(toolbar_menu.GetButtonSize()),
    fMask, fStyle);
  toolbar_main.Hide();  // Sync, folders and settings are rows at the bottom of the sidebar now
  rebar.InsertBand(toolbar_search.GetWindowHandle(),
    0, kControlMargin, 0, rcEditWindow.Width() + kControlMargin, 0, 0, 0,
    HIWORD(toolbar_search.GetButtonSize()),
    fMask, fStyle);
}

void MainDialog::InitWindowPosition() {
  win::Rect rcWindow(
      taiga::settings.GetAppPositionX(),
      taiga::settings.GetAppPositionY(),
      taiga::settings.GetAppPositionX() + taiga::settings.GetAppPositionW(),
      taiga::settings.GetAppPositionY() + taiga::settings.GetAppPositionH());

  bool first_time = rcWindow.left == -1 && rcWindow.top == -1;
  bool center_owner = first_time;

  WINDOWPLACEMENT wp = {0};
  wp.length = sizeof(WINDOWPLACEMENT);
  wp.showCmd = SW_SHOWNORMAL;

  if (taiga::settings.GetAppPositionRemember()) {
    CopyRect(&wp.rcNormalPosition, &rcWindow);
    if (taiga::settings.GetAppPositionMaximized()) {
      wp.flags = WPF_RESTORETOMAXIMIZED;
      wp.showCmd = SW_SHOWMAXIMIZED;
    }
  } else {
    wp.rcNormalPosition = {0, 0, 960, 640};
    center_owner = true;
  }

  if (taiga::settings.GetAppBehaviorStartMinimized()) {
    wp.showCmd = SW_SHOWMINIMIZED;
  }

  SetPlacement(wp);

  if (center_owner)
    CenterOwner();

  if (taiga::settings.GetAppBehaviorStartMinimized() &&
      taiga::settings.GetAppBehaviorMinimizeToTray()) {
    Show(SW_HIDE);
  }
}

////////////////////////////////////////////////////////////////////////////////

INT_PTR MainDialog::DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
  if (SnapProc(hwnd, uMsg, wParam, lParam))
    return TRUE;

  switch (uMsg) {
    case WM_MOUSEMOVE: {
      static bool tracking = false;
      if (!tracking) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
        ::TrackMouseEvent(&track);
        tracking = true;
      }
      RECT strip = rect_header_;
      ::InvalidateRect(hwnd, &strip, FALSE);
      tracking = tracking && (lParam == lParam);
      break;
    }
    case WM_MOUSELEAVE: {
      RECT strip = rect_header_;
      ::InvalidateRect(hwnd, &strip, FALSE);
      break;
    }
    case WM_LBUTTONUP: {
      const POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
      if (OnSidebarHeaderClick(pt)) return TRUE;
      if (OnNowPlayingCardClick(pt)) return TRUE;
      break;
    }

    // Log off / Shutdown
    case WM_ENDSESSION: {
      OnDestroy();
      return FALSE;
    }

    // Monitor anime folders
    case WM_MONITORCALLBACK: {
      track::monitor.Callback(*reinterpret_cast<DirectoryChangeEntry*>(lParam));
      return TRUE;
    }

    // Background library listing finished
    case WM_TAIGA_QUICKSCAN: {
      OnQuickScanListed(reinterpret_cast<void*>(lParam));
      return TRUE;
    }

    // Run a function on the UI thread (posted by background workers)
    case WM_TAIGA_RUNONUI: {
      std::unique_ptr<std::function<void()>> function(reinterpret_cast<std::function<void()>*>(lParam));
      if (function && *function) (*function)();
      return TRUE;
    }

    // Show menu
    case WM_TAIGA_SHOWMENU: {
      toolbar_wm.ShowMenu();
      return TRUE;
    }
  }

  return DialogProcDefault(hwnd, uMsg, wParam, lParam);
}

BOOL MainDialog::PreTranslateMessage(MSG* pMsg) {
  auto handle_menu_accelerator = [&]() {
    UINT command_id = 0;
    if ((pMsg->wParam >= 'A' && pMsg->wParam <= 'Z') &&
        toolbar_menu.MapAcelerator(pMsg->wParam, command_id)) {
      int button_index = toolbar_menu.GetButtonIndex(command_id);
      toolbar_menu.SetHotItem(button_index, HICF_ACCELERATOR);
      toolbar_wm.toolbar = &toolbar_menu;
      toolbar_wm.ShowMenu();
      return true;
    }
    return false;
  };

  auto is_anime_list_focused = [&]() {
    return navigation.GetCurrentPage() == kSidebarItemAnimeList &&
        ::GetFocus() == DlgAnimeList.listview.GetWindowHandle() &&
        DlgAnimeList.listview.GetSelectedCount() > 0;
  };

  switch (pMsg->message) {
    case WM_KEYDOWN: {
      // Menubar
      auto hot_item = toolbar_menu.GetHotItem();
      if (hot_item > -1) {
        switch (pMsg->wParam) {
          case VK_ESCAPE: {
            toolbar_menu.SetHotItem(-1);
            return TRUE;
          }
          case VK_RETURN:
          case VK_UP:
          case VK_DOWN: {
            toolbar_wm.toolbar = &toolbar_menu;
            toolbar_wm.ShowMenu();
            return TRUE;
          }
          case VK_LEFT:
          case VK_RIGHT: {
            switch (pMsg->wParam) {
              case VK_LEFT:
                if (--hot_item < 0)
                  hot_item = toolbar_menu.GetButtonCount() - 1;
                break;
              case VK_RIGHT:
                if (++hot_item == toolbar_menu.GetButtonCount())
                  hot_item = 0;
                break;
            }
            toolbar_menu.SetHotItem(hot_item, HICF_ARROWKEYS);
            return TRUE;
          }
          default: {
            if (handle_menu_accelerator())
              return TRUE;
            break;
          }
        }
      }

      switch (pMsg->wParam) {
        // Clear search text
        case VK_ESCAPE: {
          if (::GetFocus() == edit.GetWindowHandle()) {
            edit.SetText(L"");
            return TRUE;
          }
          break;
        }
        // Switch tabs
        case VK_TAB: {
          switch (navigation.GetCurrentPage()) {
            case kSidebarItemAnimeList:
              if (GetKeyState(VK_CONTROL) & 0x8000) {
                if (GetKeyState(VK_SHIFT) & 0x8000) {
                  DlgAnimeList.GoToPreviousTab();
                } else {
                  DlgAnimeList.GoToNextTab();
                }
                return TRUE;
              }
              break;
          }
          break;
        }
        // Search
        case VK_RETURN: {
          if (::GetFocus() == edit.GetWindowHandle()) {
            std::wstring text;
            edit.GetText(text);
            if (text.empty())
              break;
            switch (search_bar.mode) {
              case SearchMode::Service: {
                BOOL local_search = GetKeyState(VK_CONTROL) & 0x8000;
                ExecuteCommand(L"SearchAnime(" + text + L")", local_search);
                return TRUE;
              }
              case SearchMode::Feed: {
                DlgTorrent.Search(taiga::settings.GetTorrentDiscoverySearchUrl(), text);
                return TRUE;
              }
            }
          }
          break;
        }
        // Focus search box
        case 'F': {
          if (GetKeyState(VK_CONTROL) & 0x8000) {
            edit.SetFocus();
            edit.SetSel(0, -1);
            return TRUE;
          }
          break;
        }
        case VK_F3: {
          edit.SetFocus();
          edit.SetSel(0, -1);
          return TRUE;
        }
        // Play next episode
        case 'N': {
          if ((GetKeyState(VK_CONTROL) & 0x8000) && !is_anime_list_focused()) {
            track::PlayNextEpisodeOfLastWatchedAnime();
            return TRUE;
          }
          break;
        }
        // Play random anime
        case 'R': {
          if ((GetKeyState(VK_CONTROL) & 0x8000) && !is_anime_list_focused()) {
            track::PlayRandomAnime();
            return TRUE;
          }
          break;
        }
        // Synchronize list
        case 'S': {
          if (GetKeyState(VK_CONTROL) & 0x8000) {
            sync::Synchronize();
            return TRUE;
          }
          break;
        }
        // Help
        case VK_F1: {
          ExecuteLink(L"https://github.com/wrandifan/anontokyo/issues");
          return TRUE;
        }
        // Various
        case VK_F5: {
          switch (navigation.GetCurrentPage()) {
            case kSidebarItemAnimeList:
              // Scan available episodes
              ScanAvailableEpisodes(false);
              return TRUE;
            case kSidebarItemHistory:
              // Refresh history
              DlgHistory.RefreshList();
              treeview.RefreshHistoryCounter();
              return TRUE;
            case kSidebarItemStats:
              // Refresh stats
              taiga::stats.CalculateAll();
              DlgStats.Refresh();
              return TRUE;
            case kSidebarItemSearch:
              // Refresh search results
              DlgSearch.RefreshList();
              return TRUE;
            case kSidebarItemSeasons:
              // Refresh season data
              sync::GetSeason(anime::season_db.current_season);
              return TRUE;
            case kSidebarItemFeeds: {
              // Check new torrents
              edit.SetText(L"");
              track::aggregator.CheckFeed(taiga::settings.GetTorrentDiscoverySource());
              return TRUE;
            }
          }
          break;
        }
      }
      break;
    }

    case WM_SYSKEYDOWN: {
      if (IsNumericChar(pMsg->wParam)) {
        const int index = (pMsg->wParam - '0') - 1;
        const auto library_folders = taiga::settings.GetLibraryFolders();
        if (index >= 0 &&
            index < static_cast<int>(library_folders.size())) {
          Execute(library_folders.at(index));
          return TRUE;
        }
      } else if (handle_menu_accelerator()) {
        return TRUE;
      }
      break;
    }
    case WM_SYSKEYUP: {
      switch (pMsg->wParam) {
        case VK_MENU:
        case VK_F10: {
          if (!(GetKeyState(VK_SHIFT) & 0x8000)) {
            auto hot_item = toolbar_menu.GetHotItem();
            hot_item = hot_item == -1 ? 0 : -1;
            toolbar_menu.SetHotItem(hot_item, HICF_ACCELERATOR);
          }
          return TRUE;
        }
      }
      break;
    }

    // Forward mouse wheel messages to the active page
    case WM_MOUSEWHEEL: {
      // Ignoring the low-order word of wParam to avoid falling into an infinite
      // message-forwarding loop
      pMsg->wParam = MAKEWPARAM(0, HIWORD(pMsg->wParam));
      if (DlgAnimePage.IsOpen())
        return ::SendMessageW(DlgAnimePage.GetWindowHandle(), pMsg->message, pMsg->wParam, pMsg->lParam);
      switch (navigation.GetCurrentPage()) {
        case kSidebarItemAnimeList:
          return DlgAnimeList.SendMessage(
            pMsg->message, pMsg->wParam, pMsg->lParam);
        case kSidebarItemHistory:
          return DlgHistory.SendMessage(
            pMsg->message, pMsg->wParam, pMsg->lParam);
        case kSidebarItemLibrary:
          return DlgLibrary.SendMessage(
            pMsg->message, pMsg->wParam, pMsg->lParam);
        case kSidebarItemHome:
          return DlgHome.SendMessage(
            pMsg->message, pMsg->wParam, pMsg->lParam);
        case kSidebarItemSchedule:
          return DlgSchedule.SendMessage(
            pMsg->message, pMsg->wParam, pMsg->lParam);
        case kSidebarItemReview:
          return DlgReview.SendMessage(
            pMsg->message, pMsg->wParam, pMsg->lParam);
        case kSidebarItemStats:
          return DlgStats.SendMessage(
            pMsg->message, pMsg->wParam, pMsg->lParam);
        case kSidebarItemSearch:
          return DlgSearch.SendMessage(
            pMsg->message, pMsg->wParam, pMsg->lParam);
        case kSidebarItemSeasons:
          return DlgSeason.SendMessage(
            pMsg->message, pMsg->wParam, pMsg->lParam);
        case kSidebarItemFeeds:
          return DlgTorrent.SendMessage(
            pMsg->message, pMsg->wParam, pMsg->lParam);
      }
      break;
    }

    // Back & forward buttons are used for navigation
    case WM_XBUTTONUP: {
      switch (HIWORD(pMsg->wParam)) {
        case XBUTTON1:
          navigation.GoBack();
          break;
        case XBUTTON2:
          navigation.GoForward();
          break;
      }
      return TRUE;
    }
  }

  if (pMsg->message >= WM_KEYFIRST && pMsg->message <= WM_KEYLAST) {
    switch (pMsg->wParam) {
      case VK_ESCAPE:
      case VK_RETURN:
        break;  // We don't want to close the dialogs
      default:
        if (!IsModal() && IsDialogMessage(GetWindowHandle(), pMsg)) {
          return TRUE;
        }
    }
  }

  return FALSE;
}

////////////////////////////////////////////////////////////////////////////////

BOOL MainDialog::OnClose() {
  if (taiga::settings.GetAppBehaviorCloseToTray()) {
    Hide();
    return TRUE;
  }

  return FALSE;
}

BOOL MainDialog::OnDestroy() {
  if (taiga::settings.GetAppPositionRemember()) {
    WINDOWPLACEMENT wp = {0};
    wp.length = sizeof(WINDOWPLACEMENT);
    if (GetPlacement(wp)) {
      bool maximized = wp.showCmd == SW_SHOWMAXIMIZED;
      bool restore_to_maximized = (wp.showCmd == SW_SHOWMINIMIZED) &&
                                  (wp.flags & WPF_RESTORETOMAXIMIZED);
      taiga::settings.SetAppPositionMaximized(maximized || restore_to_maximized);
      win::Rect rcWindow(wp.rcNormalPosition);
      taiga::settings.SetAppPositionX(rcWindow.left);
      taiga::settings.SetAppPositionY(rcWindow.top);
      taiga::settings.SetAppPositionW(rcWindow.Width());
      taiga::settings.SetAppPositionH(rcWindow.Height());
    }
  }

  ui::EndDialog(ui::Dialog::About);
  ui::EndDialog(ui::Dialog::AnimeInformation);
  ui::EndDialog(ui::Dialog::Settings);
  ui::EndDialog(ui::Dialog::Update);

  taiga::app.Uninitialize();

  return TRUE;
}

void MainDialog::OnDropFiles(HDROP hDropInfo) {
#ifdef _DEBUG
  WCHAR buffer[MAX_PATH];
  if (DragQueryFile(hDropInfo, 0, buffer, MAX_PATH) > 0) {
    anime::Episode episode;
    track::recognition::ParseOptions parse_options;
    Meow.Parse(buffer, parse_options, episode);
    MessageBox(ReplaceVariables(taiga::settings.GetSyncNotifyFormat(), episode).c_str(), TAIGA_APP_NAME, MB_OK);
  }
#endif
}

LRESULT MainDialog::OnNotify(int idCtrl, LPNMHDR pnmh) {
  // Toolbar controls
  if (idCtrl == IDC_TOOLBAR_MENU ||
      idCtrl == IDC_TOOLBAR_MAIN ||
      idCtrl == IDC_TOOLBAR_SEARCH) {
    return OnToolbarNotify(reinterpret_cast<LPARAM>(pnmh));

  // Tree control
  } else if (idCtrl == IDC_TREE_MAIN) {
    return OnTreeNotify(reinterpret_cast<LPARAM>(pnmh));

  // Statusbar control
  } else if (idCtrl == IDC_STATUSBAR_MAIN) {
    return OnStatusbarNotify(reinterpret_cast<LPARAM>(pnmh));

  // Button control
  } else if (idCtrl == IDC_BUTTON_CANCELSEARCH) {
    if (pnmh->code == NM_CUSTOMDRAW) {
      return cancel_button.OnCustomDraw(reinterpret_cast<LPARAM>(pnmh));
    }
  }

  return 0;
}

void MainDialog::OnPaint(HDC hdc, LPPAINTSTRUCT lpps) {
  // Paint sidebar
  if (treeview.IsVisible()) {
    win::Dc dc = hdc;
    win::Rect rect;

    rect.Copy(rect_sidebar_);
    dc.FillRect(rect, ui::dark::SysColor(COLOR_3DFACE));

    rect.left = rect.right - 1;
    dc.FillRect(rect, ui::dark::SysColor(COLOR_ACTIVEBORDER));
    PaintSidebarHeader(hdc);
    if (card_anime_id_ > 0 && !sidebar_collapsed_) PaintNowPlayingCard(hdc);
  }
}

// The strip at the top of the sidebar: collapse button, account, settings.
void MainDialog::PaintSidebarHeader(HDC hdc) {
  const bool dark = ui::dark::Enabled();
  const COLORREF ink = ui::dark::SysColor(COLOR_WINDOWTEXT), dim = ui::dark::SysColor(COLOR_GRAYTEXT);
  const COLORREF accent = ui::dark::Accent();
  const COLORREF hover = dark ? RGB(52, 52, 54) : RGB(224, 226, 230);
  POINT cursor;
  ::GetCursorPos(&cursor);
  ::ScreenToClient(GetWindowHandle(), &cursor);
  const auto hot = [&](const win::Rect& r) { return ::PtInRect(&r, cursor) != 0; };
  const auto fill = [&](const win::Rect& r, COLORREF color, int radius, bool ellipse = false) {
    const HBRUSH brush = ::CreateSolidBrush(color);
    const HGDIOBJ ob = ::SelectObject(hdc, brush);
    const HGDIOBJ op = ::SelectObject(hdc, ::GetStockObject(NULL_PEN));
    if (ellipse) ::Ellipse(hdc, r.left, r.top, r.right + 1, r.bottom + 1);
    else ::RoundRect(hdc, r.left, r.top, r.right + 1, r.bottom + 1, radius, radius);
    ::SelectObject(hdc, op);
    ::SelectObject(hdc, ob);
    ::DeleteObject(brush);
  };
  static HFONT font = nullptr, symbols = nullptr;
  if (!font) {
    const int dpi = ::GetDeviceCaps(hdc, LOGPIXELSY);
    font = ::CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    symbols = ::CreateFontW(-MulDiv(12, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe MDL2 Assets");
  }
  ::SetBkMode(hdc, TRANSPARENT);
  // Collapse / expand button and settings button (Segoe MDL2 Assets glyphs)
  const auto glyph_button = [&](const win::Rect& r, const wchar_t* glyph) {
    if (hot(r)) fill(r, hover, ScaleX(8));
    RECT t = r;
    ::SelectObject(hdc, symbols);
    ::SetTextColor(hdc, ink);
    ::DrawTextW(hdc, glyph, -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  };
  glyph_button(rect_toggle_, L"\uE700");  // hamburger
  glyph_button(rect_gear_, L"\uE713");    // settings
  // Account: avatar (or the first letter), name, and sync state, in one clickable card
  std::wstring name = taiga::GetCurrentUserDisplayName();
  const bool signed_in = !name.empty();
  if (!signed_in) name = L"Sign in";
  if (hot(rect_account_)) fill(rect_account_, hover, ScaleX(10));
  const int badge = sidebar_collapsed_ ? ScaleX(38) : std::min<int>(rect_account_.Height() - ScaleY(10), ScaleX(38));
  win::Rect circle;
  const int cx = sidebar_collapsed_ ? rect_account_.left + (rect_account_.Width() - badge) / 2 : rect_account_.left + ScaleX(6);
  const int cy = rect_account_.top + (rect_account_.Height() - badge) / 2;
  circle.Set(cx, cy, cx + badge, cy + badge);
  if (const auto avatar = signed_in ? ui::GetAvatar() : nullptr) {
    const HRGN clip = ::CreateEllipticRgn(circle.left, circle.top, circle.right + 1, circle.bottom + 1);
    ::SelectClipRgn(hdc, clip);
    ::SetStretchBltMode(hdc, HALFTONE);
    ::SetBrushOrgEx(hdc, 0, 0, nullptr);
    ::StretchBlt(hdc, circle.left, circle.top, badge, badge, avatar->dc.Get(), 0, 0, avatar->rect.Width(),
                 avatar->rect.Height(), SRCCOPY);
    ::SelectClipRgn(hdc, nullptr);
    ::DeleteObject(clip);
    // a soft edge: a ring in the sidebar colour over the clipped border
    const HPEN ring = ::CreatePen(PS_SOLID, 2, ui::dark::SysColor(COLOR_3DFACE));
    const HGDIOBJ op = ::SelectObject(hdc, ring);
    const HGDIOBJ ob = ::SelectObject(hdc, ::GetStockObject(NULL_BRUSH));
    ::Ellipse(hdc, circle.left, circle.top, circle.right + 2, circle.bottom + 2);
    ::SelectObject(hdc, ob);
    ::SelectObject(hdc, op);
    ::DeleteObject(ring);
  } else {
    fill(circle, signed_in ? accent : (dark ? RGB(80, 80, 84) : RGB(190, 192, 198)), 0, true);
    RECT letter = circle;
    ::SelectObject(hdc, font);
    ::SetTextColor(hdc, signed_in ? ui::dark::AccentText() : RGB(255, 255, 255));
    const std::wstring initial = std::wstring(1, static_cast<wchar_t>(::towupper(name[0])));
    ::DrawTextW(hdc, initial.c_str(), -1, &letter, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  }
  // Sync state dot on the avatar's corner: green = synced, amber = changes waiting, grey = signed out
  const int pending = library::queue.GetItemCount();
  const COLORREF dot_color = !signed_in ? RGB(116, 127, 141) : (pending > 0 ? RGB(250, 166, 26) : RGB(67, 181, 129));
  const int dot = ScaleX(11);
  win::Rect dot_rect;
  dot_rect.Set(circle.right - dot + ScaleX(2), circle.bottom - dot + ScaleY(2), circle.right + ScaleX(2), circle.bottom + ScaleY(2));
  {
    const HBRUSH edge = ::CreateSolidBrush(ui::dark::SysColor(COLOR_3DFACE));
    const HBRUSH body = ::CreateSolidBrush(dot_color);
    const HGDIOBJ op = ::SelectObject(hdc, ::GetStockObject(NULL_PEN));
    HGDIOBJ ob = ::SelectObject(hdc, edge);
    ::Ellipse(hdc, dot_rect.left - 2, dot_rect.top - 2, dot_rect.right + 3, dot_rect.bottom + 3);
    ::SelectObject(hdc, body);
    ::Ellipse(hdc, dot_rect.left, dot_rect.top, dot_rect.right + 1, dot_rect.bottom + 1);
    ::SelectObject(hdc, ob);
    ::SelectObject(hdc, op);
    ::DeleteObject(edge);
    ::DeleteObject(body);
  }
  if (!sidebar_collapsed_) {
    static HFONT small_font = nullptr;
    if (!small_font) {
      const int dpi = ::GetDeviceCaps(hdc, LOGPIXELSY);
      small_font = ::CreateFontW(-MulDiv(8, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    }
    const int tx = circle.right + ScaleX(9), mid = rect_account_.top + rect_account_.Height() / 2;
    RECT line1{tx, mid - ScaleY(17), rect_account_.right - ScaleX(4), mid + ScaleY(1)};
    RECT line2{tx, mid + ScaleY(1), rect_account_.right - ScaleX(4), mid + ScaleY(17)};
    ::SelectObject(hdc, font);
    ::SetTextColor(hdc, signed_in ? ink : dim);
    ::DrawTextW(hdc, name.c_str(), -1, &line1, DT_LEFT | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    std::wstring state = !signed_in ? L"Sign in" : (pending > 0 ? L"{} to sync"_format(pending) : L"Synced");
    ::SelectObject(hdc, small_font);
    ::SetTextColor(hdc, dim);
    ::DrawTextW(hdc, state.c_str(), -1, &line2, DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
  }
}

bool MainDialog::OnSidebarHeaderClick(POINT pt) {
  if (::PtInRect(&rect_toggle_, pt)) {
    SetSidebarCollapsed(!sidebar_collapsed_);
    return true;
  }
  if (::PtInRect(&rect_gear_, pt)) {
    ShowDialog(ui::Dialog::Settings);
    return true;
  }
  if (::PtInRect(&rect_account_, pt)) {  // sign in / account lives with the services settings
    ShowDlgSettings(ui::kSettingsSectionServices, ui::kSettingsPageServicesMain);
    return true;
  }
  return false;
}

void MainDialog::LoadSidebarState() {
  std::string text;
  if (ReadFromFile(taiga::GetPath(taiga::Path::Data) + L"sidebar.txt", text))
    sidebar_collapsed_ = text.find('1') != std::string::npos;
}

// The rows are drawn by us, so the tree's own tooltips would pop up over the page next to the sidebar for
// every hovered row. Only the icon-only rail needs them (the names are not visible there).
static void SetSidebarTooltips(HWND tree, bool on) {
  const LONG_PTR style = ::GetWindowLongPtrW(tree, GWL_STYLE);
  ::SetWindowLongPtrW(tree, GWL_STYLE, on ? (style & ~static_cast<LONG_PTR>(TVS_NOTOOLTIPS)) : (style | TVS_NOTOOLTIPS));
}

void MainDialog::SetSidebarCollapsed(bool collapsed) {
  sidebar_collapsed_ = collapsed;
  SetSidebarTooltips(treeview.GetWindowHandle(), collapsed);
  treeview.SetItemHeight(collapsed ? ScaleY(26) : ScaleY(28));
  SaveToFile(collapsed ? "1" : "0", taiga::GetPath(taiga::Path::Data) + L"sidebar.txt");
  UpdateControlPositions();
  ::InvalidateRect(GetWindowHandle(), nullptr, TRUE);
  ::InvalidateRect(treeview.GetWindowHandle(), nullptr, TRUE);
}

// The card under the sidebar while an episode is playing: cover, title, episode, and two buttons.
void MainDialog::PaintNowPlayingCard(HDC hdc) {
  const auto item = anime::db.Find(card_anime_id_);
  if (!item || rect_card_.Width() <= 0) return;
  const bool dark = ui::dark::Enabled();
  static HFONT font = nullptr, bold = nullptr, small_font = nullptr;
  if (!font) {
    const int dpi = ::GetDeviceCaps(hdc, LOGPIXELSY);
    const auto make = [dpi](int pt, int weight) {
      return ::CreateFontW(-MulDiv(pt, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    };
    font = make(9, FW_NORMAL);
    bold = make(9, FW_SEMIBOLD);
    small_font = make(8, FW_NORMAL);
  }
  const COLORREF panel = dark ? RGB(46, 46, 48) : RGB(232, 234, 238);
  const COLORREF ink = ui::dark::SysColor(COLOR_WINDOWTEXT), dim = ui::dark::SysColor(COLOR_GRAYTEXT);
  const COLORREF accent = dark ? RGB(77, 163, 255) : RGB(0, 95, 184);

  const HBRUSH brush = ::CreateSolidBrush(panel);
  const HGDIOBJ old_brush = ::SelectObject(hdc, brush);
  const HGDIOBJ old_pen = ::SelectObject(hdc, ::GetStockObject(NULL_PEN));
  RECT card = rect_card_;
  ::RoundRect(hdc, card.left, card.top, card.right + 1, card.bottom + 1, ScaleX(10), ScaleY(10));
  ::SelectObject(hdc, old_pen);
  ::SelectObject(hdc, old_brush);
  ::DeleteObject(brush);

  const int pad = ScaleX(8);
  const int cover_h = card.bottom - card.top - 2 * pad;
  const int cover_w = cover_h * 7 / 10;
  RECT cover{card.left + pad, card.top + pad, card.left + pad + cover_w, card.top + pad + cover_h};
  if (const auto image = ui::image_db.GetImage(card_anime_id_)) {
    ::SetStretchBltMode(hdc, HALFTONE);
    ::StretchBlt(hdc, cover.left, cover.top, cover_w, cover_h, image->dc.Get(), 0, 0, image->rect.Width(),
                 image->rect.Height(), SRCCOPY);
  } else {
    const HBRUSH b = ::CreateSolidBrush(dark ? RGB(62, 62, 66) : RGB(206, 208, 212));
    ::FillRect(hdc, &cover, b);
    ::DeleteObject(b);
    ui::image_db.Load(card_anime_id_, true);
  }

  ::SetBkMode(hdc, TRANSPARENT);
  const int tx = cover.right + pad;
  RECT line{tx, card.top + pad, card.right - pad, card.top + pad + ScaleY(14)};
  ::SelectObject(hdc, small_font);
  ::SetTextColor(hdc, accent);
  ::DrawTextW(hdc, L"NOW PLAYING", -1, &line, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);

  ::SelectObject(hdc, bold);
  TEXTMETRICW tm{};
  ::GetTextMetricsW(hdc, &tm);
  RECT title{tx, line.bottom, card.right - pad, line.bottom + 3 * tm.tmHeight};  // up to three lines of title
  ::SetTextColor(hdc, ink);
  const auto name = anime::GetPreferredTitle(*item);
  ::DrawTextW(hdc, name.c_str(), -1, &title, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX | DT_EDITCONTROL);

  std::wstring episode = L"Episode " + anime::GetEpisodeRange(CurrentEpisode);
  if (item->GetEpisodeCount() > 1) episode += L" / " + std::to_wstring(item->GetEpisodeCount());
  RECT ep{tx, title.bottom + ScaleY(2), card.right - pad, title.bottom + ScaleY(2) + tm.tmHeight};
  ::SelectObject(hdc, font);
  ::SetTextColor(hdc, dim);
  ::DrawTextW(hdc, episode.c_str(), -1, &ep, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

  // Two small buttons: next episode, details
  const int bw = (card.right - pad - tx - ScaleX(4)) / 2, bh = ScaleY(20);
  rect_card_next_.Set(tx, card.bottom - pad - bh, tx + bw, card.bottom - pad);
  rect_card_info_.Set(tx + bw + ScaleX(4), card.bottom - pad - bh, card.right - pad, card.bottom - pad);
  const auto pill = [&](const win::Rect& r, const wchar_t* text) {
    const HBRUSH b = ::CreateSolidBrush(dark ? RGB(66, 66, 70) : RGB(214, 217, 223));
    const HGDIOBJ ob = ::SelectObject(hdc, b);
    const HGDIOBJ op = ::SelectObject(hdc, ::GetStockObject(NULL_PEN));
    ::RoundRect(hdc, r.left, r.top, r.right + 1, r.bottom + 1, ScaleX(8), ScaleY(8));
    ::SelectObject(hdc, op);
    ::SelectObject(hdc, ob);
    ::DeleteObject(b);
    RECT t = r;
    ::SetTextColor(hdc, ink);
    ::SelectObject(hdc, small_font);
    ::DrawTextW(hdc, text, -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  };
  pill(rect_card_next_, L"Next \u25B8");
  pill(rect_card_info_, L"Info");
}

bool MainDialog::OnNowPlayingCardClick(POINT pt) {
  if (card_anime_id_ <= 0 || !::PtInRect(&rect_card_, pt)) return false;
  if (::PtInRect(&rect_card_next_, pt)) track::PlayNextEpisode(card_anime_id_);
  else DlgAnimePage.Open(card_anime_id_);
  return true;
}

// Shows the card while a known anime is playing, hides it otherwise.
void MainDialog::UpdateNowPlayingCard() {
  int id = 0;
  if (CurrentEpisode.anime_id > 0 && anime::db.Find(CurrentEpisode.anime_id) &&
      track::media_players.play_status != track::recognition::PlayStatus::Stopped)
    id = CurrentEpisode.anime_id;
  if (id > 0 && navigation.GetCurrentPage() == kSidebarItemNowPlaying) {  // a new episode while looking at Now Playing
    static int shown_id = 0, shown_episode = 0;
    const int episode = std::max(1, anime::GetEpisodeHigh(CurrentEpisode));
    if (shown_id != id || shown_episode != episode || !DlgAnimePage.IsOpen()) {
      shown_id = id;
      shown_episode = episode;
      DlgNowPlaying.Hide();
      DlgAnimePage.Open(id, episode);
    }
  }
  if (id == card_anime_id_) return;
  card_anime_id_ = id;
  UpdateControlPositions();
  ::InvalidateRect(GetWindowHandle(), nullptr, TRUE);
}

void MainDialog::RunSidebarAction(int item) {
  switch (item) {
    case kSidebarActionSync:
      sync::Synchronize();
      break;
    case kSidebarActionSettings:
      ShowDialog(ui::Dialog::Settings);
      break;
    case kSidebarActionFolders: {
      POINT pt;
      ::GetCursorPos(&pt);
      ui::Menus.UpdateAll();
      ExecuteCommand(ui::Menus.Show(GetWindowHandle(), pt.x, pt.y, L"Folders"));
      break;
    }
  }
}

void MainDialog::OnSize(UINT uMsg, UINT nType, SIZE size) {
  switch (uMsg) {
    case WM_SIZE: {
      if (nType == SIZE_MINIMIZED) {
        if (taiga::settings.GetAppBehaviorMinimizeToTray())
          Hide();
        return;
      }
      UpdateControlPositions(&size);
      break;
    }
  }
}

////////////////////////////////////////////////////////////////////////////////

/* Taskbar */

void MainDialog::OnTaskbarCallback(UINT uMsg, LPARAM lParam) {
  // Taskbar creation notification
  if (uMsg == WM_TASKBARCREATED) {
    taskbar.Create(GetWindowHandle(), kAppSysTrayId, nullptr, TAIGA_APP_NAME);

  // Windows 7 taskbar interface
  } else if (uMsg == WM_TASKBARBUTTONCREATED) {
    taskbar_list.Initialize(GetWindowHandle());

  // Taskbar callback
  } else if (uMsg == WM_TASKBARCALLBACK) {
    switch (lParam) {
      case NIN_BALLOONSHOW: {
        break;
      }
      case NIN_BALLOONTIMEOUT: {
        taskbar.tip_type = TipType::Default;
        break;
      }
      case NIN_BALLOONUSERCLICK: {
        switch (taskbar.tip_type) {
          case TipType::NowPlaying:
            navigation.SetCurrentPage(kSidebarItemNowPlaying);
            break;
          case TipType::Search:
            ExecuteCommand(L"SearchAnime(" + CurrentEpisode.anime_title() + L")");
            break;
          case TipType::Torrent:
            navigation.SetCurrentPage(kSidebarItemFeeds);
            break;
          case TipType::UpdateFailed:
            library::queue.Check(false);
            break;
          case TipType::NotApproved:
            navigation.SetCurrentPage(kSidebarItemHistory);
            break;
        }
        ActivateWindow(GetWindowHandle());
        taskbar.tip_type = TipType::Default;
        break;
      }
      case WM_LBUTTONUP:
      case WM_LBUTTONDBLCLK: {
        ActivateWindow(GetWindowHandle());
        break;
      }
      case WM_RBUTTONUP: {
        SetForegroundWindow();
        ui::Menus.UpdateAll();
        ExecuteCommand(ui::Menus.Show(GetWindowHandle(), 0, 0, L"Tray"));
        break;
      }
    }
  }
}

////////////////////////////////////////////////////////////////////////////////

void MainDialog::ChangeStatus(std::wstring str) {
  if (!str.empty())
    str = L" " + str;  // padding
  statusbar.SetText(str.c_str());
}

void MainDialog::EnableInput(bool enable) {
  // Menus
  Menus.UpdateServices(enable);
  // Toolbars
  toolbar_main.EnableButton(kToolbarButtonSync, enable);
  toolbar_search.Enable(enable);
  // Content
  DlgAnimeList.Enable(enable);
  DlgHistory.Enable(enable);
}

void MainDialog::UpdateControlPositions(const SIZE* size) {
  // Set client area
  win::Rect rect_client;
  if (size == nullptr) {
    GetClientRect(&rect_client);
  } else {
    rect_client.Set(0, 0, size->cx, size->cy);
  }

  // Resize rebar
  rebar.SendMessage(WM_SIZE, 0, 0);
  rect_client.top += rebar.GetBarHeight();

  // Resize status bar
  win::Rect rcStatus;
  statusbar.GetClientRect(&rcStatus);
  statusbar.SendMessage(WM_SIZE, 0, 0);
  UpdateStatusTimer();
  rect_client.bottom -= rcStatus.Height();

  // Set sidebar
  rect_sidebar_.Set(0, rect_client.top, sidebar_collapsed_ ? ScaleX(58) : ScaleX(220), rect_client.bottom);
  // Resize treeview
  if (treeview.IsVisible()) {
    win::Rect rect_tree(rect_sidebar_);
    rect_tree.Inflate(-ScaleX(kControlMargin), -ScaleY(kControlMargin));
    // Header: collapse button, account and settings (side by side, or stacked in the icon-only rail)
    {
      const int b = ScaleX(30), pad = ScaleX(8), top = rect_sidebar_.top + ScaleY(6), h = ScaleY(48);
      if (sidebar_collapsed_) {
        const int x = rect_sidebar_.left + (rect_sidebar_.Width() - b) / 2;
        const int aw = ScaleX(46), ah = ScaleY(46);
        rect_toggle_.Set(x, top, x + b, top + b);
        const int ax = rect_sidebar_.left + (rect_sidebar_.Width() - aw) / 2;
        rect_account_.Set(ax, top + b + ScaleY(4), ax + aw, top + b + ScaleY(4) + ah);
        rect_gear_.Set(x, rect_account_.bottom + ScaleY(4), x + b, rect_account_.bottom + ScaleY(4) + b);
        rect_header_.Set(rect_sidebar_.left, rect_sidebar_.top, rect_sidebar_.right, rect_gear_.bottom + ScaleY(6));
      } else {
        const int by = top + (h - b) / 2;
        rect_toggle_.Set(rect_sidebar_.left + pad, by, rect_sidebar_.left + pad + b, by + b);
        rect_gear_.Set(rect_sidebar_.right - pad - b, by, rect_sidebar_.right - pad, by + b);
        rect_account_.Set(rect_toggle_.right + ScaleX(4), top, rect_gear_.left - ScaleX(4), top + h);
        rect_header_.Set(rect_sidebar_.left, rect_sidebar_.top, rect_sidebar_.right, top + h + ScaleY(6));
      }
      rect_tree.top = rect_header_.bottom;
    }
    if (card_anime_id_ > 0 && !sidebar_collapsed_) {  // the now playing card sits under the list of pages
      const int card_h = ScaleY(128);
      rect_card_.Set(rect_sidebar_.left + ScaleX(8), rect_sidebar_.bottom - card_h - ScaleY(8),
                     rect_sidebar_.right - ScaleX(8), rect_sidebar_.bottom - ScaleY(8));
      rect_tree.bottom = rect_card_.top - ScaleY(6);
    } else {
      rect_card_.Set(0, 0, 0, 0);
    }
    treeview.SetPosition(nullptr, rect_tree);
  }

  // Set content
  if (treeview.IsVisible()) {
    rect_content_.Subtract(rect_client, rect_sidebar_);
  } else {
    rect_content_ = rect_client;
  }

  // Resize content
  DlgAnimeList.SetPosition(nullptr, rect_content_);
  DlgHistory.SetPosition(nullptr, rect_content_);
  DlgReview.SetPosition(nullptr, rect_content_);
  DlgSchedule.SetPosition(nullptr, rect_content_);
  DlgHome.SetPosition(nullptr, rect_content_);
  DlgLibrary.SetPosition(nullptr, rect_content_);
  DlgAnimePage.SetPosition(rect_content_);
  DlgNowPlaying.SetPosition(nullptr, rect_content_);
  DlgSearch.SetPosition(nullptr, rect_content_);
  DlgSeason.SetPosition(nullptr, rect_content_);
  DlgStats.SetPosition(nullptr, rect_content_);
  DlgTorrent.SetPosition(nullptr, rect_content_);
}

void MainDialog::UpdateStatusTimer() {
  win::Rect rect;
  GetClientRect(&rect);

  auto anime_item = anime::db.Find(CurrentEpisode.anime_id);

  if (anime_item && IsUpdateAllowed(*anime_item, CurrentEpisode, true)) {
    auto timer = taiga::timers.timer(taiga::kTimerMedia);
    int seconds = timer ? timer->ticks() : 0;
    bool waiting_for_media_player = seconds == 0 &&
        taiga::settings.GetSyncUpdateWaitPlayer();

    std::wstring str = L"List update in " + ToTimeString(seconds);
    if (waiting_for_media_player)
      str += L" (waiting for media player to close)";

    statusbar.SetPartText(1, str.c_str());
    statusbar.SetPartTipText(1, str.c_str());
    statusbar.SetPartTipText(2, L"Cancel update");

    const int icon_width = ScaleX(16);
    win::Dc hdc = statusbar.GetDC();
    hdc.AttachFont(statusbar.GetFont());
    const int timer_width = ScaleX(5) + icon_width + ScaleX(5) + GetTextWidth(hdc.Get(), str) + ScaleX(4);
    hdc.DetachFont();
    const int cancel_width = ScaleX(5) + icon_width + ScaleX(16);

    statusbar.SetPartWidth(0, rect.Width() - timer_width - cancel_width);
    statusbar.SetPartWidth(1, timer_width);
    statusbar.SetPartWidth(2, cancel_width);

  } else {
    statusbar.SetPartWidth(0, rect.Width());
    statusbar.SetPartWidth(1, 0);
    statusbar.SetPartWidth(2, 0);
  }
}

// One child row per library folder under "Library" (only when there is more than one).
void MainDialog::RefreshLibraryRows() {
  if (treeview.hti.size() <= static_cast<size_t>(kSidebarItemLibrary)) return;
  const HTREEITEM parent = treeview.hti[kSidebarItemLibrary];
  while (const HTREEITEM child = treeview.GetNextItem(parent, TVGN_CHILD)) treeview.DeleteItem(child);
  treeview.library_hti.clear();
  const auto folders = taiga::settings.GetLibraryFolders();
  if (folders.size() > 1) {
    std::vector<std::wstring> names;
    for (const auto& f : folders) {
      auto name = std::filesystem::path(f).filename().wstring();
      if (name.empty()) name = f;
      names.push_back(name);
    }
    for (size_t i = 0; i < folders.size(); ++i) {
      const bool duplicate = std::count(names.begin(), names.end(), names[i]) > 1;
      treeview.library_hti.push_back(treeview.InsertItem(duplicate ? folders[i].c_str() : names[i].c_str(), ui::kIcon16_Folder,
                                                         kLibraryFolderRow + static_cast<int>(i), parent));
    }
    treeview.Expand(parent, true);
  }
  ::InvalidateRect(treeview.GetWindowHandle(), nullptr, TRUE);
}

void MainDialog::SelectLibraryRoot(int index) {
  if (index >= 0 && index < static_cast<int>(treeview.library_hti.size())) treeview.SelectItem(treeview.library_hti[index]);
}

void MainDialog::UpdateTip() {
  std::wstring tip = TAIGA_APP_NAME;

  if (taiga::app.options.debug_mode)
    tip += L" [debug]";

  if (taiga::app.options.allow_multiple_instances)
    tip += L" @ " + sync::GetCurrentServiceName();
  
  if (const auto anime_item = anime::db.Find(CurrentEpisode.anime_id)) {
    tip += L"\nWatching: " + anime::GetPreferredTitle(*anime_item);

    if (anime_item->GetEpisodeCount() != 1) {
      tip += PushString(L" #", anime::GetEpisodeRange(CurrentEpisode));
    }
  }

  taskbar.Modify(tip.c_str());
}

void MainDialog::UpdateTitle() {
  std::wstring title = TAIGA_APP_NAME;

  if (taiga::app.options.debug_mode)
    title += L" [debug]";

  const auto display_name = taiga::GetCurrentUserDisplayName();
  if (!display_name.empty())
    title += L" \u2013 " + display_name;
  if (taiga::app.options.debug_mode || taiga::app.options.allow_multiple_instances)
    title += L" @ " + sync::GetCurrentServiceName();

  if (const auto anime_item = anime::db.Find(CurrentEpisode.anime_id)) {
    title += L" \u2013 " + anime::GetPreferredTitle(*anime_item);

    if (anime_item->GetEpisodeCount() != 1) {
      title += PushString(L" #", anime::GetEpisodeRange(CurrentEpisode));
    }

    if (taiga::settings.GetSyncUpdateOutOfRange()) {
      if (anime::GetEpisodeLow(CurrentEpisode) >
          anime_item->GetMyLastWatchedEpisode() + 1) {
        title += L" (out of range)";
      }
    }
  }

  SetText(title);
  UpdateNowPlayingCard();
}

////////////////////////////////////////////////////////////////////////////////

int MainDialog::Navigation::GetCurrentPage() {
  return current_page_;
}

void MainDialog::Navigation::SetCurrentPage(int page, bool add_to_history) {
  // With nothing playing there is nothing to show under Now Playing (the old, empty details view): Home instead
  if (page == kSidebarItemNowPlaying && CurrentEpisode.anime_id == anime::ID_UNKNOWN)
    page = kSidebarItemHome;

  if (page == current_page_) {
    // Choosing the page under an open anime page goes back to it (Now Playing is the anime page itself)
    if (page != kSidebarItemNowPlaying && DlgAnimePage.IsOpen()) {
      DlgAnimePage.Close();
      if (add_to_history) Record();
    }
    return;
  }

  int previous_page = current_page_;
  current_page_ = page;

  RefreshSearchText(previous_page);

  #define DISPLAY_PAGE(item, dialog, resource_id) \
    case item: \
      if (!dialog.IsWindow()) dialog.Create(resource_id, parent->GetWindowHandle(), false); \
      parent->UpdateControlPositions(); \
      dialog.Show(); \
      break;
  switch (current_page_) {
    DISPLAY_PAGE(kSidebarItemNowPlaying, DlgNowPlaying, IDD_ANIME_INFO);
    DISPLAY_PAGE(kSidebarItemAnimeList, DlgAnimeList, IDD_ANIME_LIST);
    DISPLAY_PAGE(kSidebarItemHistory, DlgHistory, IDD_HISTORY);
    DISPLAY_PAGE(kSidebarItemStats, DlgStats, IDD_STATS);
    DISPLAY_PAGE(kSidebarItemReview, DlgReview, IDD_REVIEW);
    DISPLAY_PAGE(kSidebarItemSchedule, DlgSchedule, IDD_SCHEDULE);
    DISPLAY_PAGE(kSidebarItemHome, DlgHome, IDD_HOME);
    DISPLAY_PAGE(kSidebarItemLibrary, DlgLibrary, IDD_LIBRARY);
    DISPLAY_PAGE(kSidebarItemSearch, DlgSearch, IDD_SEARCH);
    DISPLAY_PAGE(kSidebarItemSeasons, DlgSeason, IDD_SEASON);
    DISPLAY_PAGE(kSidebarItemFeeds, DlgTorrent, IDD_TORRENT);
  }
  #undef DISPLAY_PAGE

  if (current_page_ != kSidebarItemNowPlaying) DlgNowPlaying.Hide();
  if (current_page_ != kSidebarItemAnimeList) DlgAnimeList.Hide();
  if (current_page_ != kSidebarItemHistory) DlgHistory.Hide();
  if (current_page_ != kSidebarItemStats) DlgStats.Hide();
  if (current_page_ != kSidebarItemReview) DlgReview.Hide();
  if (current_page_ != kSidebarItemSchedule) DlgSchedule.Hide();
  if (current_page_ != kSidebarItemHome) DlgHome.Hide();
  if (current_page_ != kSidebarItemLibrary) DlgLibrary.Hide();
  DlgAnimePage.Close();
  // Now Playing is the anime page of what is playing (the old details view only when it is not recognized)
  if (current_page_ == kSidebarItemNowPlaying && CurrentEpisode.anime_id > 0 && anime::db.Find(CurrentEpisode.anime_id)) {
    DlgNowPlaying.Hide();
    DlgAnimePage.Open(CurrentEpisode.anime_id, std::max(1, anime::GetEpisodeHigh(CurrentEpisode)));
  }
  if (current_page_ != kSidebarItemSearch) DlgSearch.Hide();
  if (current_page_ != kSidebarItemSeasons) DlgSeason.Hide();
  if (current_page_ != kSidebarItemFeeds) DlgTorrent.Hide();

  if (current_page_ == kSidebarItemLibrary && DlgLibrary.GetRoot() >= 0 &&
      DlgLibrary.GetRoot() < static_cast<int>(parent->treeview.library_hti.size()))
    parent->treeview.SelectItem(parent->treeview.library_hti[DlgLibrary.GetRoot()]);
  else {
    HTREEITEM row = parent->treeview.hti.at(current_page_);
    if (!row && current_page_ == kSidebarItemSeasons) row = parent->treeview.hti.at(kSidebarItemLibrary);
    if (row) parent->treeview.SelectItem(row);
  }

  ui::Menus.UpdateView();
  Refresh(add_to_history);
}

MainDialog::Navigation::State MainDialog::Navigation::Capture() const {
  State state;
  state.page = current_page_;
  if (DlgAnimePage.IsOpen()) {
    state.anime_id = DlgAnimePage.GetId();
    state.anime_tab = DlgAnimePage.GetTab();
  }
  if (current_page_ == kSidebarItemLibrary) {
    state.library_root = DlgLibrary.GetRoot();
    state.library_path = DlgLibrary.GetPath();
  }
  return state;
}

void MainDialog::Navigation::Restore(const State& state) {
  restoring_ = true;
  if (state.page != current_page_) {
    SetCurrentPage(state.page, false);  // also closes the anime page
  } else if (state.anime_id == 0 && DlgAnimePage.IsOpen()) {
    DlgAnimePage.Close();
  }
  if (state.page == kSidebarItemLibrary)
    DlgLibrary.RestoreState(state.library_root, state.library_path);
  if (state.anime_id > 0)
    DlgAnimePage.Open(state.anime_id, 0, state.anime_tab);
  restoring_ = false;
}

void MainDialog::Navigation::GoBack() {
  if (index_ > 0) {
    --index_;
    Restore(states_.at(index_));
  }
}

void MainDialog::Navigation::GoForward() {
  if (index_ + 1 < static_cast<int>(states_.size())) {
    ++index_;
    Restore(states_.at(index_));
  }
}

void MainDialog::Navigation::Record() {
  if (restoring_ || paused_ > 0 || current_page_ < 0) return;
  const auto state = Capture();
  if (index_ >= 0 && index_ < static_cast<int>(states_.size()) && states_[index_] == state) return;
  states_.resize(index_ + 1);  // a new step drops what was ahead
  states_.push_back(state);
  if (states_.size() > 60) states_.erase(states_.begin());
  index_ = static_cast<int>(states_.size()) - 1;
}

void MainDialog::Navigation::UpdateCurrent() {
  if (restoring_ || paused_ > 0 || index_ < 0 || index_ >= static_cast<int>(states_.size())) return;
  states_[index_] = Capture();
}

void MainDialog::Navigation::Refresh(bool add_to_history) {
  if (add_to_history) Record();
}

void MainDialog::Navigation::RefreshSearchText(int previous_page) {
  std::wstring cue_text;
  switch (current_page_) {
    case kSidebarItemAnimeList:
    case kSidebarItemSeasons:
      parent->search_bar.mode = SearchMode::Service;
      cue_text = L"Filter list or search " + sync::GetCurrentServiceName();
      break;
    case kSidebarItemNowPlaying:
    case kSidebarItemHome:
    case kSidebarItemLibrary:
    case kSidebarItemHistory:
    case kSidebarItemStats:
    case kSidebarItemReview:
    case kSidebarItemSchedule:
    case kSidebarItemSearch:
      parent->search_bar.mode = SearchMode::Service;
      cue_text = L"Search " + sync::GetCurrentServiceName() + L" for anime";
      break;
    case kSidebarItemFeeds:
      parent->search_bar.mode = SearchMode::Feed;
      cue_text = L"Search for torrents";
      break;
  }
  parent->edit.SetCueBannerText(cue_text.c_str());

  switch (current_page_) {
    case kSidebarItemAnimeList:
    case kSidebarItemSeasons:
    case kSidebarItemSearch:
    case kSidebarItemFeeds:
      parent->search_bar.filters.text[current_page_] = parent->search_bar.text[current_page_];
      break;
    default:
      parent->search_bar.filters.text[current_page_].clear();
      parent->search_bar.text[current_page_].clear();
      break;
  }
  parent->edit.SetText(parent->search_bar.text[current_page_]);
}

}  // namespace ui
