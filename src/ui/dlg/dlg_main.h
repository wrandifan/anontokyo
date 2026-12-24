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

#pragma once

#include <map>
#include <vector>

#include <windows/win/common_controls.h>
#include <windows/win/dialog.h>
#include <windows/win/gdi.h>
#include <windows/win/snappable.h>

#include "media/anime_filter.h"

constexpr unsigned int WM_TAIGA_SHOWMENU = WM_USER + 1337;
constexpr unsigned int WM_TAIGA_QUICKSCAN = WM_USER + 1338;
constexpr unsigned int WM_TAIGA_RUNONUI = WM_USER + 1340;  // lParam: heap std::function<void()>

namespace ui {

enum MainToolbarButtons {
  kToolbarButtonSync = 200,
  kToolbarButtonFolders = 202,
  kToolbarButtonTools = 203,
  kToolbarButtonSettings = 205,
  kToolbarButtonDebug = 207
};

enum class SearchMode {
  None,
  Service,
  Feed,
};

enum SidebarItems {
  kSidebarItemNowPlaying,
  kSidebarItemSeparator1,
  kSidebarItemHome,
  kSidebarItemAnimeList,
  kSidebarItemHistory,
  kSidebarItemStats,
  kSidebarItemReview,
  kSidebarItemLibrary,
  kSidebarItemSeparator2,
  kSidebarItemSearch,
  kSidebarItemSeasons,
  kSidebarItemSchedule,
  kSidebarItemFeeds,
  // Not pages: rows at the bottom of the sidebar that do something when clicked
  kSidebarItemSeparator3,
  kSidebarActionSync,
  kSidebarActionFolders,
  kSidebarActionSettings
};

class MainDialog : public win::Dialog, public win::Snappable {
public:
  MainDialog();
  virtual ~MainDialog() {}

  INT_PTR DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
  BOOL OnClose();
  BOOL OnCommand(WPARAM wParam, LPARAM lParam);
  BOOL OnDestroy();
  void OnDropFiles(HDROP hDropInfo);
  BOOL OnInitDialog();
  LRESULT OnNotify(int idCtrl, LPNMHDR pnmh);
  void OnPaint(HDC hdc, LPPAINTSTRUCT lpps);
  void OnSize(UINT uMsg, UINT nType, SIZE size);
  void OnTaskbarCallback(UINT uMsg, LPARAM lParam);
  LRESULT OnStatusbarNotify(LPARAM lParam);
  LRESULT OnToolbarNotify(LPARAM lParam);
  LRESULT OnTreeNotify(LPARAM lParam);
  BOOL PreTranslateMessage(MSG* pMsg);

public:
  void ChangeStatus(std::wstring str = L"");
  void EnableInput(bool enable = true);
  void UpdateControlPositions(const SIZE* size = nullptr);
  void UpdateStatusTimer();
  void UpdateTip();
  void UpdateNowPlayingCard();  // shows or hides the card under the sidebar
  void UpdateTitle();

  class Navigation {
  public:
    Navigation() : current_page_(-1), index_(-1), parent(nullptr) {}
    int GetCurrentPage();
    void SetCurrentPage(int page, bool add_to_history = true);
    void GoBack();
    void GoForward();
    bool CanGoBack() const { return index_ > 0; }
    bool CanGoForward() const { return index_ + 1 < static_cast<int>(states_.size()); }
    void Refresh(bool add_to_history);
    void RefreshSearchText(int previous_page);

    // History is a stack of states: the sidebar page plus what is open on it (an anime page and its tab,
    // a Library folder). Record() pushes the current state; Back and Forward restore the states around it.
    struct State {
      int page = -1;
      int anime_id = 0;
      int anime_tab = 0;
      int library_root = -1;
      std::wstring library_path;
      bool operator==(const State& o) const {
        return page == o.page && anime_id == o.anime_id && anime_tab == o.anime_tab &&
               library_root == o.library_root && library_path == o.library_path;
      }
    };
    void Record();         // pushes the state on screen (nothing when it is the current entry already)
    void UpdateCurrent();  // the current entry changed in place (another tab of the anime page)
    struct Pause {         // no history while a page sets itself up (SetRoot + NavigateTo count as one step)
      Pause() { ++paused_; }
      ~Pause() { --paused_; }
    };
    MainDialog* parent;
  private:
    State Capture() const;
    void Restore(const State& state);
    int current_page_;
    int index_;
    std::vector<State> states_;
    bool restoring_ = false;
    static inline int paused_ = 0;
  } navigation;

private:
  void PaintNowPlayingCard(HDC hdc);
  void PaintSidebarHeader(HDC hdc);
  bool OnSidebarHeaderClick(POINT pt);
  void LoadSidebarState();
  void SetSidebarCollapsed(bool collapsed);
  win::Rect rect_header_, rect_toggle_, rect_account_, rect_gear_;
  bool OnNowPlayingCardClick(POINT pt);
  void RunSidebarAction(int item);
  win::Rect rect_card_, rect_card_next_, rect_card_info_;
  int card_anime_id_ = 0;
  bool sidebar_collapsed_ = false;

public:
  bool IsSidebarCollapsed() const { return sidebar_collapsed_; }

private:
  void CreateDialogControls();
  void InitWindowPosition();

  class ToolbarWithMenu {
  public:
    ToolbarWithMenu() : button_index(-1), hook(nullptr), toolbar(nullptr) {}
    static LRESULT CALLBACK HookProc(int code, WPARAM wParam, LPARAM lParam);
    void ShowMenu();
    int button_index;
    HHOOK hook;
    win::Toolbar* toolbar;
  } toolbar_wm;

public:
  // Rows for the library folders below "Library" (rebuilt when the folders change)
  void RefreshLibraryRows();
  // Marks library folder `index` as the selected sidebar row
  void SelectLibraryRoot(int index);
  static constexpr int kLibraryFolderRow = 1000;  // item data of the folder rows: 1000 + index

  // TreeView control
  class MainTree : public win::TreeView {
  public:
    LRESULT WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
    bool IsSeparator(int page);
    BOOL IsVisible();
    void RefreshHistoryCounter();
    std::vector<HTREEITEM> hti;
    std::vector<HTREEITEM> library_hti;  // one row per library folder, below "Library"
  } treeview;

  // Edit control
  class EditSearch : public win::Edit {
    LRESULT WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
  } edit;

  // Cancel button
  class CancelButton : public win::Window {
  public:
    LRESULT WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
    LRESULT OnCustomDraw(LPARAM lParam);
  } cancel_button;

  // Statusbar
  class StatusBar : public win::StatusBar {
  public:
    LRESULT WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
  } statusbar;

  // Other controls
  win::Rebar rebar;
  win::Toolbar toolbar_menu, toolbar_main, toolbar_search;

  // Search bar
  class SearchBar {
  public:
    SearchBar() : mode(SearchMode::None), parent(nullptr) {}
    SearchMode mode;
    MainDialog* parent;
    anime::Filters filters;
    std::map<int, std::wstring> text;
  } search_bar;

private:
  win::Rect rect_content_, rect_sidebar_;
};

extern MainDialog DlgMain;

}  // namespace ui
