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
#include <optional>
#include <string>

#include <windows/win/common_controls.h>
#include <windows/win/dialog.h>
#include <windows/win/gdi.h>

namespace anime {
enum class MyStatus;
class Item;
}

namespace ui {

enum AnimeListAction {
  kAnimeListActionNothing,
  kAnimeListActionEdit,
  kAnimeListActionOpenFolder,
  kAnimeListActionPlayNext,
  kAnimeListActionInfo,
  kAnimeListActionPage,
};

enum AnimeListColumn {
  kColumnUnknown,
  kColumnAnimeRating,
  kColumnAnimeSeason,
  kColumnAnimeStatus,
  kColumnAnimeTitle,
  kColumnAnimeType,
  kColumnUserLastUpdated,
  kColumnUserProgress,
  kColumnUserRating,
  kColumnUserDateStarted,
  kColumnUserDateCompleted,
  kColumnUserNotes,
};

class AnimeListDialog : public win::Dialog {
public:
  AnimeListDialog();
  virtual ~AnimeListDialog() {}

  INT_PTR DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
  void OnContextMenu(HWND hwnd, POINT pt);
  BOOL OnInitDialog();
  LRESULT OnListNotify(LPARAM lParam);
  LRESULT OnListCustomDraw(LPARAM lParam);
  LRESULT OnNotify(int idCtrl, LPNMHDR pnmh);
  void OnSize(UINT uMsg, UINT nType, SIZE size);
  LRESULT OnTabNotify(LPARAM lParam);

  int GetCurrentId();
  std::vector<int> GetCurrentIds();
  anime::Item* GetCurrentItem();
  anime::MyStatus GetCurrentStatus();
  const std::wstring& GetCurrentCustomList() const;
  void SelectTab(int tab_index);
  void RebuildIdCache();

  int GetListIndex(int anime_id);
  void RefreshList(std::optional<anime::MyStatus> status = std::nullopt,
                   bool custom_list_tab = false);
  void RefreshListItem(int anime_id);
  void RefreshListItemColumns(int index, const anime::Item& anime_item);
  void RefreshTabs(std::optional<anime::MyStatus> status = std::nullopt);

  void MoveTab(int from_tab, int to_tab);
  void MoveTabLive(int from, int to);
  void CommitTabOrder();
  static std::wstring TabText(LPARAM param);
  void LoadTabOrder();
  void SaveTabOrder() const;
  static std::wstring TabKey(LPARAM param);
  void GoToPreviousTab();
  void GoToNextTab();

  // Classic list or cover grid (the toggle in the page's corner)
  void SetGridMode(bool grid);
  bool IsGridMode() const { return grid_mode_; }
  void SelectAnimeId(int anime_id);  // selects that row of the list (menu commands act on the selection)
  void UpdateGrid();
  bool DropOnTab(int tab_index, const std::vector<int>& anime_ids);
  int HighlightDropTab(bool dragging);
  void DismissTooltips();  // hides the list's hover tips (they float above anything drawn over the list)

public:
  // List-view control
  class ListView : public win::ListView {
  public:
    ListView();

    LRESULT WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);

    void DrawAiringStatus(HDC hdc, RECT* rc, anime::Item& anime_item);
    void DrawProgressBar(HDC hdc, RECT* rc, int index, anime::Item& anime_item);
    void DrawProgressText(HDC hdc, RECT* rc, anime::Item& anime_item);
    void DrawScoreBox(HDC hdc, RECT* rc, int index, UINT uItemState, anime::Item& anime_item);

    void ExecuteCommand(AnimeListAction action, int anime_id);

    int GetDefaultSortOrder(AnimeListColumn column);
    int GetSortType(AnimeListColumn column);
    void RefreshItem(int index);
    void SortFromSettings();

    class ColumnData {
    public:
      AnimeListColumn column;
      bool visible;
      int index;
      int order;
      unsigned short width;
      unsigned short width_default;
      unsigned short width_min;
      int alignment;
      std::wstring name;
      std::wstring key;
    };
    std::map<AnimeListColumn, ColumnData> columns;
    void InitializeColumns(bool reset = false);
    void InsertColumns();
    void MoveColumn(int index, int new_visible_order);
    void SetColumnSize(int index, unsigned short width);
    AnimeListColumn FindColumnAtSubItemIndex(int index);
    void RefreshColumns(bool reset = false);
    void RefreshLastUpdateColumn();
    void UpdateColumnSetting(const AnimeListColumn column) const;
    static AnimeListColumn TranslateColumnName(const std::wstring& name);

    win::Rect button_rect[3];
    bool button_visible[3];
    bool progress_bars_visible;
    bool dragging;
    win::ImageList drag_image;
    int hot_item;
    std::map<int, int> id_cache;
    win::Tooltip tooltips;
    AnimeListDialog* parent;
  } listview;

  // Other controls
  class TabControl : public win::Tab {
  public:
    LRESULT WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);
    AnimeListDialog* parent = nullptr;
    int press_index = -1;
    POINT press_point{};
    bool dragging = false;
    HWND ghost = nullptr;  // floating label while a tab is held
  } tab;

private:
  anime::MyStatus current_status_;
  bool grid_mode_ = true;
  std::wstring current_custom_list_;  // empty: a status tab is selected
  std::vector<std::wstring> tab_order_;  // saved tab order, see TabKey()
};

extern AnimeListDialog DlgAnimeList;

}  // namespace ui
