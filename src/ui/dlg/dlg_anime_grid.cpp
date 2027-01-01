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

#include "ui/dark_mode.h"
#include "ui/dlg/dlg_anime_grid.h"

#include <windowsx.h>
#include <uxtheme.h>

#include <algorithm>

#include "base/format.h"
#include "base/gfx.h"
#include "base/string.h"
#include "media/anime_db.h"
#include "media/anime_item.h"
#include "media/anime_util.h"
#include "track/play.h"
#include "ui/command.h"
#include "ui/dialog.h"
#include "ui/dlg/dlg_anime_list.h"
#include "ui/dlg/dlg_anime_page.h"
#include "ui/dlg/dlg_main.h"
#include "ui/menu.h"
#include "ui/resource.h"
#include "ui/ui.h"

namespace ui {

AnimeGrid DlgAnimeGrid;

namespace {
constexpr wchar_t kViewClass[] = L"AnontokyoAnimeGrid", kToggleClass[] = L"AnontokyoAnimeToggle";
constexpr UINT_PTR kCoverTimer = 1;
}  // namespace

void AnimeGrid::Create(HWND parent) {
  if (view_) return;
  WNDCLASSW wc{};
  wc.style = CS_DBLCLKS;
  wc.hInstance = ::GetModuleHandleW(nullptr);
  wc.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
  wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT { return DlgAnimeGrid.ViewProc(h, m, w, l); };
  wc.lpszClassName = kViewClass;
  ::RegisterClassW(&wc);
  wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT { return DlgAnimeGrid.ToggleProc(h, m, w, l); };
  wc.lpszClassName = kToggleClass;
  ::RegisterClassW(&wc);
  view_ = ::CreateWindowExW(0, kViewClass, L"", WS_CHILD | WS_VSCROLL | WS_CLIPSIBLINGS, 0, 0, 10, 10, parent, nullptr,
                            ::GetModuleHandleW(nullptr), nullptr);
  if (ui::dark::Enabled()) ::SetWindowTheme(view_, L"DarkMode_Explorer", nullptr);  // dark scrollbar
  toggle_ = ::CreateWindowExW(0, kToggleClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 10, 10, parent, nullptr,
                              ::GetModuleHandleW(nullptr), nullptr);
  const int dpi = ::GetDeviceCaps(::GetDC(nullptr), LOGPIXELSY);
  const auto make = [dpi](int pt, int weight, const wchar_t* face) {
    return ::CreateFontW(-MulDiv(pt, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
  };
  font_ = make(9, FW_NORMAL, L"Segoe UI");
  bold_ = make(9, FW_SEMIBOLD, L"Segoe UI");
  small_ = make(8, FW_NORMAL, L"Segoe UI");
  symbol_ = make(11, FW_NORMAL, L"Segoe UI Symbol");
}

void AnimeGrid::SetIds(std::vector<int> ids) {
  ids_ = std::move(ids);
  if (view_) ::InvalidateRect(view_, nullptr, FALSE);
}

void AnimeGrid::SetPosition(const RECT& r) {
  if (view_) ::SetWindowPos(view_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER);
}

void AnimeGrid::SetToggleRect(const RECT& r) {
  if (toggle_) ::SetWindowPos(toggle_, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, 0);
}

void AnimeGrid::Show(bool show) {
  if (!view_) return;
  ::ShowWindow(view_, show ? SW_SHOW : SW_HIDE);
  if (show) ::InvalidateRect(view_, nullptr, TRUE);
}

bool AnimeGrid::IsVisible() const { return view_ && ::IsWindowVisible(view_); }

void AnimeGrid::Invalidate() {
  if (view_ && ::IsWindowVisible(view_)) ::InvalidateRect(view_, nullptr, FALSE);
}

void AnimeGrid::UpdateScrollbar(int client_height) {
  SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS};
  si.nMin = 0;
  si.nMax = std::max<int>(0, content_height_ - 1);
  si.nPage = client_height;
  scroll_ = std::clamp<int>(scroll_, 0, std::max<int>(0, content_height_ - client_height));
  si.nPos = scroll_;
  ::SetScrollInfo(view_, SB_VERT, &si, TRUE);
}

void AnimeGrid::Paint(HDC hdc, const RECT& client) {
  hits_.clear();
  const bool dark = ui::dark::Enabled();
  const COLORREF back = ui::dark::SysColor(COLOR_WINDOW);
  const COLORREF ink = ui::dark::SysColor(COLOR_WINDOWTEXT), dim = ui::dark::SysColor(COLOR_GRAYTEXT);
  const COLORREF accent = ui::dark::Accent();
  const COLORREF panel = dark ? RGB(56, 56, 60) : RGB(226, 228, 232);
  {
    const HBRUSH b = ::CreateSolidBrush(dark ? RGB(32, 32, 32) : RGB(255, 255, 255));
    ::FillRect(hdc, &client, b);
    ::DeleteObject(b);
  }
  (void)back;
  ::SetBkMode(hdc, TRANSPARENT);
  const int margin = ScaleX(20), card_w = ScaleX(150), cover_h = ScaleY(212), gap = ScaleX(18);
  const int card_h = cover_h + ScaleY(60), row_gap = ScaleY(18);
  const int top = ScaleY(36);  // leaves room for the toggle in the corner
  const int per_row = std::max<int>(1, (client.right - 2 * margin + gap) / (card_w + gap));
  const int extra = std::max<int>(0, client.right - 2 * margin + gap - per_row * (card_w + gap)) / per_row;  // spread leftover space
  missing_cover_ = false;
  const auto fill_round = [&](const RECT& r, COLORREF color, int radius, bool ellipse = false) {
    const HBRUSH b = ::CreateSolidBrush(color);
    const HGDIOBJ ob = ::SelectObject(hdc, b);
    const HGDIOBJ op = ::SelectObject(hdc, ::GetStockObject(NULL_PEN));
    if (ellipse) ::Ellipse(hdc, r.left, r.top, r.right + 1, r.bottom + 1);
    else ::RoundRect(hdc, r.left, r.top, r.right + 1, r.bottom + 1, radius, radius);
    ::SelectObject(hdc, op);
    ::SelectObject(hdc, ob);
    ::DeleteObject(b);
  };
  const auto text_at = [&](const std::wstring& text, RECT r, HFONT font, COLORREF color, UINT flags) {
    ::SelectObject(hdc, font);
    ::SetTextColor(hdc, color);
    ::DrawTextW(hdc, text.c_str(), -1, &r, flags | DT_NOPREFIX);
  };

  for (size_t i = 0; i < ids_.size(); ++i) {
    const int col = static_cast<int>(i) % per_row, row = static_cast<int>(i) / per_row;
    RECT r{margin + col * (card_w + gap + extra), top + row * (card_h + row_gap), 0, 0};
    r.right = r.left + card_w;
    r.bottom = r.top + card_h;
    hits_.push_back({Hit::Card, r, ids_[i]});
    RECT s = r;
    ::OffsetRect(&s, 0, -scroll_);
    if (s.bottom < 0 || s.top > client.bottom) continue;
    const auto item = anime::db.Find(ids_[i]);
    if (!item) continue;

    RECT cover{s.left, s.top, s.left + card_w, s.top + cover_h};
    if (const auto image = ui::image_db.GetImage(ids_[i])) {
      ::SetStretchBltMode(hdc, HALFTONE);
      ::SetBrushOrgEx(hdc, 0, 0, nullptr);
      ::StretchBlt(hdc, cover.left, cover.top, card_w, cover_h, image->dc.Get(), 0, 0, image->rect.Width(), image->rect.Height(), SRCCOPY);
    } else {
      fill_round(cover, panel, 0);
      ui::image_db.Load(ids_[i], true);
      missing_cover_ = true;
    }
    if (ids_[i] == selected_) {  // selection ring
      const HPEN pen = ::CreatePen(PS_SOLID, ScaleX(3), accent);
      const HGDIOBJ op = ::SelectObject(hdc, pen);
      const HGDIOBJ ob = ::SelectObject(hdc, ::GetStockObject(NULL_BRUSH));
      ::Rectangle(hdc, cover.left, cover.top, cover.right, cover.bottom);
      ::SelectObject(hdc, ob);
      ::SelectObject(hdc, op);
      ::DeleteObject(pen);
    }

    const int progress = item->GetMyLastWatchedEpisode(), total = item->GetEpisodeCount();
    // progress strip along the bottom of the cover
    if (total > 0 && progress > 0) {
      RECT strip{cover.left, cover.bottom - ScaleY(5), cover.right, cover.bottom};
      const HBRUSH b0 = ::CreateSolidBrush(RGB(30, 30, 32));
      ::FillRect(hdc, &strip, b0);
      ::DeleteObject(b0);
      strip.right = strip.left + card_w * std::min(progress, total) / total;
      const HBRUSH b1 = ::CreateSolidBrush(RGB(80, 190, 100));
      ::FillRect(hdc, &strip, b1);
      ::DeleteObject(b1);
    }
    // score chip
    if (item->GetMyScore() > 0) {
      RECT chip{cover.left + ScaleX(6), cover.top + ScaleY(6), cover.left + ScaleX(50), cover.top + ScaleY(24)};
      fill_round(chip, RGB(20, 20, 22), ScaleX(10));
      text_at(L"\u2605 {}"_format(item->GetMyScore()), chip, small_, RGB(255, 210, 90), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    // play button when the next episode is on disk
    const bool ready = item->GetMyStatus() != anime::MyStatus::Completed && item->IsEpisodeAvailable(progress + 1) &&
                       (total <= 0 || progress + 1 <= total);
    if (ready) {
      const int d = ScaleX(32);
      RECT p{cover.right - d - ScaleX(8), cover.bottom - d - ScaleY(14), cover.right - ScaleX(8), cover.bottom - ScaleY(14)};
      fill_round(p, accent, 0, true);
      RECT pt = p;
      pt.left += ScaleX(2);
      text_at(L"\u25B6", pt, symbol_, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      RECT hit = p;
      ::OffsetRect(&hit, 0, scroll_);
      hits_.push_back({Hit::Play, hit, ids_[i]});
    }
    text_at(anime::GetPreferredTitle(*item), RECT{s.left, cover.bottom + ScaleY(6), s.left + card_w, cover.bottom + ScaleY(40)}, bold_, ink,
            DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS | DT_EDITCONTROL);
    std::wstring sub = total > 0 ? L"{} / {}"_format(progress, total) : L"Ep {}"_format(progress);
    if (ready) sub += L" · ready";
    text_at(sub, RECT{s.left, cover.bottom + ScaleY(40), s.left + card_w, cover.bottom + ScaleY(58)}, small_, ready ? accent : dim,
            DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
  }
  if (ids_.empty()) {
    text_at(L"Nothing in this list.", RECT{margin, top, client.right - margin, top + ScaleY(24)}, font_, dim, DT_LEFT | DT_SINGLELINE);
  }
  const int rows = (static_cast<int>(ids_.size()) + per_row - 1) / per_row;
  content_height_ = top + rows * (card_h + row_gap) + ScaleY(10);
  UpdateScrollbar(client.bottom);
  if (missing_cover_) ::SetTimer(view_, kCoverTimer, 2000, nullptr);
}

void AnimeGrid::ContextMenu(int id, POINT screen) {
  const auto item = anime::db.Find(id);
  if (!item) return;
  DlgAnimeList.SelectAnimeId(id);
  std::vector<int> ids{id};
  ui::Menus.UpdateAll(item);
  const auto command = ui::Menus.Show(DlgMain.GetWindowHandle(), screen.x, screen.y, L"RightClick");
  LPARAM parameter = id;
  if (command == L"EditDelete()" || command.rfind(L"ToggleCustomList(", 0) == 0 || command == L"NewCustomList()")
    parameter = reinterpret_cast<LPARAM>(&ids);
  if (!command.empty()) ExecuteCommand(command, 0, parameter);
}

LRESULT AnimeGrid::ViewProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      const HDC hdc = ::BeginPaint(hwnd, &ps);
      RECT client{};
      ::GetClientRect(hwnd, &client);
      const HDC mem = ::CreateCompatibleDC(hdc);
      const HBITMAP bitmap = ::CreateCompatibleBitmap(hdc, client.right, client.bottom);
      const auto old = ::SelectObject(mem, bitmap);
      Paint(mem, client);
      ::BitBlt(hdc, 0, 0, client.right, client.bottom, mem, 0, 0, SRCCOPY);
      ::SelectObject(mem, old);
      ::DeleteObject(bitmap);
      ::DeleteDC(mem);
      ::EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_SIZE:
      ::InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    case WM_TIMER:
      if (wparam == kCoverTimer) ::KillTimer(hwnd, kCoverTimer);
      ::InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    case WM_VSCROLL: {
      SCROLLINFO si{sizeof(si), SIF_ALL};
      ::GetScrollInfo(hwnd, SB_VERT, &si);
      int pos = si.nPos;
      switch (LOWORD(wparam)) {
        case SB_LINEUP: pos -= ScaleY(30); break;
        case SB_LINEDOWN: pos += ScaleY(30); break;
        case SB_PAGEUP: pos -= si.nPage; break;
        case SB_PAGEDOWN: pos += si.nPage; break;
        case SB_THUMBTRACK: pos = si.nTrackPos; break;
      }
      scroll_ = pos;
      ::InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    }
    case WM_MOUSEWHEEL:
      scroll_ -= GET_WHEEL_DELTA_WPARAM(wparam) * ScaleY(80) / WHEEL_DELTA;
      scroll_ = std::max(0, scroll_);
      ::InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
      ::SetFocus(hwnd);
      const POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) + scroll_};
      // the play button sits on top of its card, so look at those first
      for (int pass = 0; pass < 2; ++pass)
        for (const auto& hit : hits_) {
          if ((pass == 0) != (hit.kind == Hit::Play) || !::PtInRect(&hit.rect, pt)) continue;
          selected_ = hit.id;
          DlgAnimeList.SelectAnimeId(hit.id);
          ::InvalidateRect(hwnd, nullptr, FALSE);
          if (hit.kind == Hit::Play) track::PlayNextEpisode(hit.id);
          else if (message == WM_LBUTTONDBLCLK) DlgAnimePage.Open(hit.id);
          else {
            press_id_ = hit.id;
            press_ = POINT{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ::SetCapture(hwnd);
          }
          return 0;
        }
      return 0;
    }
    case WM_MOUSEMOVE: {
      if (press_id_ <= 0) break;
      const POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
      if (!dragging_ && (std::abs(pt.x - press_.x) > ::GetSystemMetrics(SM_CXDRAG) ||
                         std::abs(pt.y - press_.y) > ::GetSystemMetrics(SM_CYDRAG)))
        dragging_ = true;
      if (dragging_)  // cards can be dropped on the tabs above the grid
        ::SetCursor(::LoadCursor(nullptr, DlgAnimeList.HighlightDropTab(true) >= 0 ? IDC_HAND : IDC_NO));
      return 0;
    }
    case WM_LBUTTONUP: {
      const int id = press_id_;
      const bool dropped = dragging_;
      if (::GetCapture() == hwnd) ::ReleaseCapture();  // clears the drag state (WM_CAPTURECHANGED)
      if (dropped && id > 0) {
        const int target = DlgAnimeList.HighlightDropTab(true);
        DlgAnimeList.HighlightDropTab(false);
        DlgAnimeList.DropOnTab(target, std::vector<int>{id});
      }
      return 0;
    }
    case WM_CAPTURECHANGED:
      if (dragging_) DlgAnimeList.HighlightDropTab(false);
      dragging_ = false;
      press_id_ = 0;
      return 0;
    case WM_RBUTTONUP: {
      const POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) + scroll_};
      for (const auto& hit : hits_)
        if (hit.kind == Hit::Card && ::PtInRect(&hit.rect, pt)) {
          selected_ = hit.id;
          ::InvalidateRect(hwnd, nullptr, FALSE);
          POINT screen{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
          ::ClientToScreen(hwnd, &screen);
          ContextMenu(hit.id, screen);
          return 0;
        }
      return 0;
    }
    case WM_KEYDOWN:
      if (wparam == VK_ESCAPE && ::GetCapture() == hwnd) ::ReleaseCapture();
      if (wparam == VK_RETURN && selected_ > 0) DlgAnimePage.Open(selected_);
      return 0;
    case WM_SETCURSOR: {
      POINT pt;
      ::GetCursorPos(&pt);
      ::ScreenToClient(hwnd, &pt);
      pt.y += scroll_;
      for (const auto& hit : hits_)
        if (::PtInRect(&hit.rect, pt)) {
          ::SetCursor(::LoadCursor(nullptr, IDC_HAND));
          return TRUE;
        }
      break;
    }
  }
  return ::DefWindowProcW(hwnd, message, wparam, lparam);
}

// The two-segment switch in the page's corner: classic list / covers.
LRESULT AnimeGrid::ToggleProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  switch (message) {
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      const HDC hdc = ::BeginPaint(hwnd, &ps);
      RECT client{};
      ::GetClientRect(hwnd, &client);
      const bool dark = ui::dark::Enabled();
      const HBRUSH back = ::CreateSolidBrush(ui::dark::SysColor(COLOR_3DFACE));
      ::FillRect(hdc, &client, back);
      ::DeleteObject(back);
      ::SetBkMode(hdc, TRANSPARENT);
      const int half = client.right / 2;
      for (int i = 0; i < 2; ++i) {
        RECT r{i * half + 2, 2, (i + 1) * half - 2, client.bottom - 2};
        const bool active = (i == 1) == grid_mode_;
        const HBRUSH b = ::CreateSolidBrush(active ? ui::dark::Accent() : (dark ? RGB(52, 52, 55) : RGB(226, 228, 232)));
        const HGDIOBJ ob = ::SelectObject(hdc, b);
        const HGDIOBJ op = ::SelectObject(hdc, ::GetStockObject(NULL_PEN));
        ::RoundRect(hdc, r.left, r.top, r.right + 1, r.bottom + 1, ScaleX(10), ScaleY(10));
        ::SelectObject(hdc, op);
        ::SelectObject(hdc, ob);
        ::DeleteObject(b);
        ::SelectObject(hdc, bold_);
        ::SetTextColor(hdc, active ? RGB(255, 255, 255) : ui::dark::SysColor(COLOR_WINDOWTEXT));
        ::DrawTextW(hdc, i == 0 ? L"List" : L"Covers", -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      }
      ::EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_LBUTTONDOWN: {
      RECT client{};
      ::GetClientRect(hwnd, &client);
      DlgAnimeList.SetGridMode(GET_X_LPARAM(lparam) >= client.right / 2);
      return 0;
    }
    case WM_SETCURSOR:
      ::SetCursor(::LoadCursor(nullptr, IDC_HAND));
      return TRUE;
  }
  return ::DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace ui
