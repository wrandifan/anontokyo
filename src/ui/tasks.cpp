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

#include "ui/tasks.h"

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <vector>

#include "base/gfx.h"
#include "ui/dlg/dlg_main.h"

namespace ui {

namespace {

struct Row {
  std::wstring key, text;
  size_t done = 0, total = 0;
  HWND label = nullptr, bar = nullptr;
};

std::vector<Row> rows;
HWND panel = nullptr;
bool registered = false;

LRESULT CALLBACK PanelProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  return ::DefWindowProcW(hwnd, message, wparam, lparam);
}

void Layout() {
  if (rows.empty()) {
    if (panel) ::DestroyWindow(panel);
    panel = nullptr;
    return;
  }
  const HWND owner = DlgMain.GetWindowHandle();
  if (!panel) {
    if (!registered) {
      WNDCLASSW wc{};
      wc.lpfnWndProc = PanelProc;
      wc.hInstance = ::GetModuleHandleW(nullptr);
      wc.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
      wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
      wc.lpszClassName = L"AnontokyoTasks";
      ::RegisterClassW(&wc);
      registered = true;
    }
    panel = ::CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"AnontokyoTasks", L"",
                              WS_POPUP | WS_BORDER, 0, 0, 10, 10, owner, nullptr, ::GetModuleHandleW(nullptr), nullptr);
  }
  const int pad = ScaleX(8), width = ScaleX(380), row_height = ScaleY(34);
  const int height = static_cast<int>(rows.size()) * row_height + pad;
  RECT rc{};
  ::GetWindowRect(owner, &rc);
  const int x = rc.right - width - ScaleX(24), y = rc.bottom - height - ScaleY(48);
  ::SetWindowPos(panel, HWND_TOP, x, y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);

  const auto font = ::GetStockObject(DEFAULT_GUI_FONT);
  int top = pad / 2;
  for (auto& row : rows) {
    if (!row.label) {
      row.label = ::CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS, 0, 0, 0, 0,
                                    panel, nullptr, nullptr, nullptr);
      row.bar = ::CreateWindowExW(0, PROGRESS_CLASSW, L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, panel, nullptr, nullptr, nullptr);
      ::SendMessage(row.label, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    ::SetWindowPos(row.label, nullptr, pad, top, width - 2 * pad - 2, ScaleY(14), SWP_NOZORDER | SWP_NOACTIVATE);
    ::SetWindowPos(row.bar, nullptr, pad, top + ScaleY(16), width - 2 * pad - 2, ScaleY(12), SWP_NOZORDER | SWP_NOACTIVATE);
    ::SetWindowTextW(row.label, row.text.c_str());
    LONG_PTR style = ::GetWindowLongPtr(row.bar, GWL_STYLE);
    if (row.total > 0) {
      if (style & PBS_MARQUEE) {
        ::SendMessage(row.bar, PBM_SETMARQUEE, FALSE, 0);
        ::SetWindowLongPtr(row.bar, GWL_STYLE, style & ~static_cast<LONG_PTR>(PBS_MARQUEE));
      }
      ::SendMessage(row.bar, PBM_SETRANGE32, 0, static_cast<LPARAM>(row.total));
      ::SendMessage(row.bar, PBM_SETPOS, static_cast<WPARAM>(std::min(row.done, row.total)), 0);
    } else if (!(style & PBS_MARQUEE)) {
      ::SetWindowLongPtr(row.bar, GWL_STYLE, style | PBS_MARQUEE);
      ::SendMessage(row.bar, PBM_SETMARQUEE, TRUE, 30);
    }
    top += row_height;
  }
}

}  // namespace

void SetTask(const std::wstring& key, const std::wstring& text, size_t done, size_t total) {
  auto it = std::find_if(rows.begin(), rows.end(), [&key](const Row& r) { return r.key == key; });
  if (it == rows.end()) {
    rows.push_back(Row{key});
    it = rows.end() - 1;
  }
  it->text = text;
  it->done = done;
  it->total = total;
  Layout();
}

void EndTask(const std::wstring& key) {
  const auto it = std::find_if(rows.begin(), rows.end(), [&key](const Row& r) { return r.key == key; });
  if (it == rows.end()) return;
  if (it->label) ::DestroyWindow(it->label);
  if (it->bar) ::DestroyWindow(it->bar);
  rows.erase(it);
  Layout();
}

}  // namespace ui
