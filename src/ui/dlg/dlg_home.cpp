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
#include "ui/dlg/dlg_home.h"

#include <windows.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <ctime>

#include "base/file.h"
#include "base/format.h"
#include "base/gfx.h"
#include "base/json.h"
#include "base/string.h"
#include "media/anime_db.h"
#include "media/anime_item.h"
#include "media/anime_util.h"
#include "taiga/path.h"
#include "taiga/resource.h"
#include "taiga/settings.h"
#include "track/play.h"
#include "ui/dialog.h"
#include "ui/dlg/dlg_main.h"
#include "ui/dlg/dlg_anime_page.h"
#include "ui/resource.h"
#include "ui/ui.h"

namespace ui {

HomeDialog DlgHome;

namespace {

constexpr wchar_t kViewClass[] = L"AnontokyoHomeView";
constexpr UINT_PTR kRefreshTimer = 1, kCoverTimer = 2;

std::wstring Countdown(long long at, long long now) {
  const long long diff = at - now;
  if (diff <= 0) return L"aired";
  const long long d = diff / 86400, h = (diff % 86400) / 3600, m = (diff % 3600) / 60;
  if (d > 0) return L"in {}d {}h"_format(d, h);
  if (h > 0) return L"in {}h {}m"_format(h, m);
  return L"in {}m"_format(std::max<long long>(m, 1));
}

long long UpdatedAt(const anime::Item& item) {
  const auto& text = item.GetMyLastUpdated();
  return text.empty() ? 0 : _wtoll(text.c_str());
}

const wchar_t* StatusName(anime::MyStatus status) {
  switch (status) {
    case anime::MyStatus::Watching: return L"Watching";
    case anime::MyStatus::Completed: return L"Completed";
    case anime::MyStatus::OnHold: return L"On hold";
    case anime::MyStatus::Dropped: return L"Dropped";
    case anime::MyStatus::PlanToWatch: return L"Plan to watch";
    default: return L"";
  }
}

}  // namespace

BOOL HomeDialog::OnInitDialog() {
  static bool registered = false;
  if (!registered) {
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = [](HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
      return DlgHome.ViewProc(hwnd, message, wparam, lparam);
    };
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kViewClass;
    ::RegisterClassW(&wc);
    registered = true;
  }
  view_ = ::CreateWindowExW(0, kViewClass, L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_CLIPSIBLINGS, 0, 0, 10, 10,
                            GetWindowHandle(), nullptr, ::GetModuleHandleW(nullptr), nullptr);
  if (ui::dark::Enabled()) ::SetWindowTheme(view_, L"DarkMode_Explorer", nullptr);  // dark scrollbars
  const HDC screen = ::GetDC(nullptr);
  const int dpi = ::GetDeviceCaps(screen, LOGPIXELSY);
  ::ReleaseDC(nullptr, screen);
  const auto make = [dpi](int pt, int weight, const wchar_t* face) {
    return ::CreateFontW(-MulDiv(pt, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
  };
  font_ = make(9, FW_NORMAL, L"Segoe UI");
  bold_ = make(9, FW_SEMIBOLD, L"Segoe UI");
  small_ = make(8, FW_NORMAL, L"Segoe UI");
  heading_ = make(14, FW_SEMIBOLD, L"Segoe UI");
  title_ = make(20, FW_SEMIBOLD, L"Segoe UI");
  symbol_ = make(11, FW_NORMAL, L"Segoe UI Symbol");
  ::SetTimer(view_, kRefreshTimer, 30 * 1000, nullptr);
  Rebuild();
  return TRUE;
}

INT_PTR HomeDialog::DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
  switch (uMsg) {
    case WM_SHOWWINDOW:
      if (wParam) Rebuild();  // the list may have changed since the page was last seen
      break;
    case WM_MOUSEWHEEL:
      if (view_) return ::SendMessageW(view_, uMsg, wParam, lParam);
      break;
  }
  return DialogProcDefault(hwnd, uMsg, wParam, lParam);
}

void HomeDialog::OnSize(UINT uMsg, UINT nType, SIZE size) {
  if (uMsg != WM_SIZE || !view_) return;
  ::SetWindowPos(view_, nullptr, 0, 0, size.cx, size.cy, SWP_NOZORDER);  // the view lays out on its WM_SIZE
}

// Episodes of shown-on-the-list anime that air soon, read from the Schedule page's saved week
// (no network). The row stays empty until the Schedule has been opened once.
void HomeDialog::ReadSchedule() {
  const std::wstring path = taiga::GetPath(taiga::Path::Data) + L"schedule_cache.json";
  WIN32_FILE_ATTRIBUTE_DATA info{};
  if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &info)) {
    airing_.clear();
    airing_stamp_ = 0;
    return;
  }
  const unsigned long long stamp =
      (static_cast<unsigned long long>(info.ftLastWriteTime.dwHighDateTime) << 32) | info.ftLastWriteTime.dwLowDateTime;
  if (stamp == airing_stamp_) return;
  std::string content;
  Json json;
  if (!ReadFromFile(path, content) || !JsonParseString(content, json) || !json.is_object() || !json.contains("entries"))
    return;  // half written: try again on the next rebuild
  airing_stamp_ = stamp;
  airing_.clear();
  for (const auto& e : json["entries"])
    airing_.push_back({e.value("at", 0LL), e.value("id", 0), e.value("ep", 0)});
}

void HomeDialog::LoadAiringSoon(Section& section) {
  ReadSchedule();
  const long long now = std::time(nullptr);
  std::vector<Airing> found;
  for (const auto& e : airing_) {
    if (e.at < now - 3600 || e.at > now + 3 * 86400) continue;
    const auto item = anime::db.Find(e.id);
    if (!item) continue;
    const auto status = item->GetMyStatus();
    if (status != anime::MyStatus::Watching && status != anime::MyStatus::PlanToWatch) continue;
    found.push_back(e);
  }
  std::sort(found.begin(), found.end(), [](const Airing& a, const Airing& b) { return a.at < b.at; });
  for (const auto& f : found) {
    Card card;
    card.anime_id = f.id;
    card.title = anime::GetPreferredTitle(*anime::db.Find(f.id));
    card.subtitle = L"EP{} · {}"_format(f.episode, Countdown(f.at, now));
    section.cards.push_back(std::move(card));
  }
}

void HomeDialog::Rebuild() {
  const auto old = sections_;
  sections_.clear();

  Section next{L"Continue watching", L"Nothing in progress. Add a show to Currently watching to see it here."};
  Section soon{L"Airing soon", L"Open Schedule once to fill this row with what airs in the next days."};
  Section recent{L"Recently updated", L"Nothing updated yet."};
  Section plan{L"Plan to watch", L"Your plan to watch list is empty."};

  struct Entry { const anime::Item* item; long long updated; bool ready; int next_ep; };
  std::vector<Entry> watching, recently, planning;
  for (auto& [id, item] : anime::db.items) {
    const auto status = item.GetMyStatus();
    if (status == anime::MyStatus::NotInList) continue;
    const long long updated = UpdatedAt(item);
    if (status == anime::MyStatus::Watching) {
      const int ep = item.GetMyLastWatchedEpisode() + 1;
      const int total = item.GetEpisodeCount();
      if (total > 0 && ep > total) continue;
      watching.push_back({&item, updated, item.IsEpisodeAvailable(ep), ep});
    }
    if (updated > 0) recently.push_back({&item, updated, false, 0});
    if (status == anime::MyStatus::PlanToWatch) planning.push_back({&item, updated, false, 0});
  }
  std::sort(watching.begin(), watching.end(), [](const Entry& a, const Entry& b) {
    return a.ready != b.ready ? a.ready : a.updated > b.updated;
  });
  std::sort(recently.begin(), recently.end(), [](const Entry& a, const Entry& b) { return a.updated > b.updated; });
  std::sort(planning.begin(), planning.end(), [](const Entry& a, const Entry& b) {
    return anime::GetPreferredTitle(*a.item) < anime::GetPreferredTitle(*b.item);
  });

  for (const auto& e : watching) {
    Card card;
    card.anime_id = e.item->GetId();
    card.title = anime::GetPreferredTitle(*e.item);
    card.subtitle = L"Ep {}{}"_format(e.next_ep, e.ready ? L" · ready" : L"");
    card.ready = e.ready;
    next.cards.push_back(std::move(card));
    if (next.cards.size() >= 40) break;
  }
  LoadAiringSoon(soon);
  for (const auto& e : recently) {
    Card card;
    card.anime_id = e.item->GetId();
    card.title = anime::GetPreferredTitle(*e.item);
    card.subtitle = L"{} · Ep {}"_format(StatusName(e.item->GetMyStatus()), e.item->GetMyLastWatchedEpisode());
    recent.cards.push_back(std::move(card));
    if (recent.cards.size() >= 30) break;
  }
  for (const auto& e : planning) {
    Card card;
    card.anime_id = e.item->GetId();
    card.title = anime::GetPreferredTitle(*e.item);
    const int total = e.item->GetEpisodeCount();
    card.subtitle = total > 0 ? L"{} eps"_format(total) : L"";
    plan.cards.push_back(std::move(card));
    if (plan.cards.size() >= 40) break;
  }
  sections_ = {std::move(next), std::move(soon), std::move(plan), std::move(recent)};
  // keep each row's scroll position over a refresh
  for (size_t i = 0; i < sections_.size() && i < old.size(); ++i) sections_[i].offset = old[i].offset;
  Layout();
}

void HomeDialog::Layout() {
  if (!view_) return;
  RECT client{};
  ::GetClientRect(view_, &client);
  const int margin = ScaleX(28), card_w = ScaleX(124), cover_h = ScaleY(176), gap = ScaleX(14);
  const int row_h = cover_h + ScaleY(6) + ScaleY(34) + ScaleY(16);
  int y = ScaleY(70);  // below the greeting
  const int visible = std::max<int>(card_w, client.right - 2 * margin);
  for (auto& s : sections_) {
    s.top = y;
    const int header = ScaleY(34);
    s.row = {margin, y + header, margin + visible, y + header + row_h};
    int x = 0;
    for (auto& c : s.cards) {
      c.rect = {margin + x, s.row.top, margin + x + card_w, s.row.bottom};
      x += card_w + gap;
    }
    const int total = x > 0 ? x - gap : 0;
    s.max_offset = std::max(0, total - visible);
    s.offset = std::clamp(s.offset, 0, s.max_offset);
    s.right = {client.right - margin - ScaleX(28), y + ScaleY(4), client.right - margin, y + ScaleY(30)};
    s.left = {s.right.left - ScaleX(32), s.right.top, s.right.left - ScaleX(4), s.right.bottom};
    if (s.cards.empty()) s.row.bottom = s.row.top + ScaleY(28);
    y = s.row.bottom + ScaleY(26);
  }
  content_height_ = y;
  UpdateScrollbar();
  ::InvalidateRect(view_, nullptr, TRUE);
}

void HomeDialog::UpdateScrollbar() {
  RECT client{};
  ::GetClientRect(view_, &client);
  SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS};
  si.nMin = 0;
  si.nMax = std::max<int>(0, content_height_ - 1);
  si.nPage = client.bottom;
  scroll_ = std::clamp<int>(scroll_, 0, std::max<int>(0, content_height_ - client.bottom));
  si.nPos = scroll_;
  ::SetScrollInfo(view_, SB_VERT, &si, TRUE);
}

void HomeDialog::ScrollTo(int position) {
  scroll_ = position;
  UpdateScrollbar();  // clamps
  ::InvalidateRect(view_, nullptr, FALSE);
}

void HomeDialog::ScrollRow(Section& section, int direction) {
  const int step = (ScaleX(124) + ScaleX(14)) * 3;
  section.offset = std::clamp(section.offset + direction * step, 0, section.max_offset);
  ::InvalidateRect(view_, nullptr, FALSE);
}

void HomeDialog::Paint(HDC hdc, const RECT& client) {
  const bool dark = ui::dark::Enabled();
  const COLORREF back = dark ? RGB(32, 32, 32) : RGB(255, 255, 255);
  const COLORREF ink = dark ? RGB(236, 236, 236) : RGB(30, 30, 30);
  const COLORREF dim = dark ? RGB(160, 160, 165) : RGB(110, 110, 115);
  const COLORREF accent = ui::dark::Accent();
  const HBRUSH back_brush = ::CreateSolidBrush(back);
  ::FillRect(hdc, &client, back_brush);
  ::DeleteObject(back_brush);
  ::SetBkMode(hdc, TRANSPARENT);

  const int margin = ScaleX(28);
  // Greeting
  {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &now);
    const wchar_t* greeting = tm.tm_hour < 5 ? L"Good night" : tm.tm_hour < 12 ? L"Good morning" : tm.tm_hour < 18 ? L"Good afternoon" : L"Good evening";
    std::wstring text = greeting;
    const auto name = taiga::GetCurrentUserDisplayName();
    if (!name.empty()) text += L", " + name;
    RECT r{margin, ScaleY(16) - scroll_, client.right - margin, ScaleY(56) - scroll_};
    ::SelectObject(hdc, title_);
    ::SetTextColor(hdc, ink);
    ::DrawTextW(hdc, text.c_str(), -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
  }

  missing_covers_ = false;
  const int card_w = ScaleX(124), cover_h = ScaleY(176);
  if (scaled_size_.cx != card_w || scaled_size_.cy != cover_h) {
    for (auto& [id, cover] : scaled_) ::DeleteObject(cover.bitmap);
    scaled_.clear();
    scaled_size_ = {card_w, cover_h};
  }
  const HDC cache_dc = ::CreateCompatibleDC(hdc);
  for (auto& s : sections_) {
    RECT head{margin, s.top - scroll_, s.left.left - ScaleX(8), s.top + ScaleY(34) - scroll_};
    // the section spans heading + cards; skip it only when all of it is off screen
    if (s.row.bottom - scroll_ + ScaleY(4) < 0 || head.top > client.bottom) continue;
    ::SelectObject(hdc, heading_);
    ::SetTextColor(hdc, ink);
    ::DrawTextW(hdc, s.title.c_str(), -1, &head, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    // Arrows
    ::SelectObject(hdc, symbol_);
    for (int i = 0; i < 2; ++i) {
      RECT r = i == 0 ? s.left : s.right;
      ::OffsetRect(&r, 0, -scroll_);
      const bool enabled = i == 0 ? s.offset > 0 : s.offset < s.max_offset;
      if (s.max_offset == 0) continue;
      const HBRUSH b = ::CreateSolidBrush(dark ? RGB(52, 52, 54) : RGB(230, 231, 234));
      const HGDIOBJ ob = ::SelectObject(hdc, b);
      const HGDIOBJ op = ::SelectObject(hdc, ::GetStockObject(NULL_PEN));
      ::Ellipse(hdc, r.left, r.top, r.right + 1, r.bottom + 1);
      ::SelectObject(hdc, op);
      ::SelectObject(hdc, ob);
      ::DeleteObject(b);
      ::SetTextColor(hdc, enabled ? ink : (dark ? RGB(90, 90, 92) : RGB(190, 190, 192)));
      ::DrawTextW(hdc, i == 0 ? L"\u2039" : L"\u203A", -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      ::SelectObject(hdc, symbol_);
    }

    if (s.cards.empty()) {
      RECT r{margin, s.row.top - scroll_, client.right - margin, s.row.top + ScaleY(28) - scroll_};
      ::SelectObject(hdc, font_);
      ::SetTextColor(hdc, dim);
      ::DrawTextW(hdc, s.empty_text.c_str(), -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      continue;
    }

    const int saved = ::SaveDC(hdc);
    ::IntersectClipRect(hdc, s.row.left, s.row.top - scroll_ - ScaleY(2), s.row.right, s.row.bottom - scroll_ + ScaleY(2));
    for (const auto& c : s.cards) {
      RECT r = c.rect;
      ::OffsetRect(&r, -s.offset, -scroll_);
      if (r.right < s.row.left || r.left > s.row.right) continue;
      RECT cover{r.left, r.top, r.left + card_w, r.top + cover_h};
      if (const auto image = ui::image_db.GetImage(c.anime_id)) {
        auto& [source, scaled] = scaled_[c.anime_id];
        const auto current = static_cast<HBITMAP>(::GetCurrentObject(image->dc.Get(), OBJ_BITMAP));
        if (!scaled || source != current) {  // the slow smooth scaling runs once per cover, not on every repaint
          if (scaled) ::DeleteObject(scaled);
          source = current;
          scaled = ::CreateCompatibleBitmap(hdc, card_w, cover_h);
          const HGDIOBJ prev = ::SelectObject(cache_dc, scaled);
          ::SetStretchBltMode(cache_dc, HALFTONE);
          ::SetBrushOrgEx(cache_dc, 0, 0, nullptr);
          ::StretchBlt(cache_dc, 0, 0, card_w, cover_h, image->dc.Get(), 0, 0, image->rect.Width(),
                       image->rect.Height(), SRCCOPY);
          ::SelectObject(cache_dc, prev);
        }
        const HGDIOBJ prev = ::SelectObject(cache_dc, scaled);
        ::BitBlt(hdc, cover.left, cover.top, card_w, cover_h, cache_dc, 0, 0, SRCCOPY);
        ::SelectObject(cache_dc, prev);
      } else {
        const HBRUSH b = ::CreateSolidBrush(dark ? RGB(52, 52, 54) : RGB(226, 228, 232));
        ::FillRect(hdc, &cover, b);
        ::DeleteObject(b);
        ui::image_db.Load(c.anime_id, true);
        missing_covers_ = true;
      }
      if (c.ready) {  // play button on the cover
        const int d = ScaleX(34);
        RECT p{cover.right - d - ScaleX(8), cover.bottom - d - ScaleY(8), cover.right - ScaleX(8), cover.bottom - ScaleY(8)};
        const HBRUSH b = ::CreateSolidBrush(accent);
        const HGDIOBJ ob = ::SelectObject(hdc, b);
        const HGDIOBJ op = ::SelectObject(hdc, ::GetStockObject(NULL_PEN));
        ::Ellipse(hdc, p.left, p.top, p.right + 1, p.bottom + 1);
        ::SelectObject(hdc, op);
        ::SelectObject(hdc, ob);
        ::DeleteObject(b);
        ::SelectObject(hdc, symbol_);
        ::SetTextColor(hdc, ui::dark::AccentText());
        p.left += ScaleX(2);
        ::DrawTextW(hdc, L"\u25B6", -1, &p, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      }
      RECT t{r.left, cover.bottom + ScaleY(6), r.left + card_w, cover.bottom + ScaleY(40)};
      ::SelectObject(hdc, bold_);
      ::SetTextColor(hdc, ink);
      ::DrawTextW(hdc, c.title.c_str(), -1, &t, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX | DT_EDITCONTROL);
      RECT sub{r.left, cover.bottom + ScaleY(40), r.left + card_w, cover.bottom + ScaleY(56)};
      ::SelectObject(hdc, small_);
      ::SetTextColor(hdc, c.ready ? accent : dim);
      ::DrawTextW(hdc, c.subtitle.c_str(), -1, &sub, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    ::RestoreDC(hdc, saved);
  }
  ::DeleteDC(cache_dc);
  if (missing_covers_) ::SetTimer(view_, kCoverTimer, 2000, nullptr);
}

LRESULT HomeDialog::ViewProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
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
      Layout();
      return 0;
    case WM_TIMER:
      if (wparam == kRefreshTimer && ::IsWindowVisible(hwnd)) Rebuild();
      if (wparam == kCoverTimer) {
        ::KillTimer(hwnd, kCoverTimer);
        ::InvalidateRect(hwnd, nullptr, FALSE);
      }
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
      ScrollTo(pos);
      return 0;
    }
    case WM_GETDLGCODE:
      return DLGC_WANTARROWS;  // otherwise IsDialogMessage eats the arrow keys
    case WM_KEYDOWN: {
      RECT client{};
      ::GetClientRect(hwnd, &client);
      switch (wparam) {
        case VK_UP: ScrollTo(scroll_ - ScaleY(40)); break;
        case VK_DOWN: ScrollTo(scroll_ + ScaleY(40)); break;
        case VK_PRIOR: ScrollTo(scroll_ - client.bottom); break;
        case VK_NEXT: ScrollTo(scroll_ + client.bottom); break;
        case VK_HOME: ScrollTo(0); break;
        case VK_END: ScrollTo(content_height_); break;
      }
      return 0;
    }
    case WM_MOUSEWHEEL: {
      const POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
      POINT local = pt;
      ::ScreenToClient(hwnd, &local);
      const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
      // over a row with shift, or sideways wheel: scroll that row; otherwise the page
      if (GET_KEYSTATE_WPARAM(wparam) & MK_SHIFT) {
        for (auto& s : sections_) {
          RECT r = s.row;
          ::OffsetRect(&r, 0, -scroll_);
          if (::PtInRect(&r, local)) {
            ScrollRow(s, delta > 0 ? -1 : 1);
            return 0;
          }
        }
      }
      ScrollTo(scroll_ - delta * ScaleY(60) / WHEEL_DELTA);
      return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
      ::SetFocus(hwnd);
      const POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
      const POINT content{pt.x, pt.y + scroll_};
      for (auto& s : sections_) {
        if (s.max_offset > 0) {
          if (::PtInRect(&s.left, content)) { ScrollRow(s, -1); return 0; }
          if (::PtInRect(&s.right, content)) { ScrollRow(s, 1); return 0; }
        }
        if (!::PtInRect(&s.row, content)) continue;
        for (const auto& c : s.cards) {
          RECT r = c.rect;
          ::OffsetRect(&r, -s.offset, 0);
          if (!::PtInRect(&r, content)) continue;
          const int d = ScaleX(34), card_w = ScaleX(124), cover_h = ScaleY(176);
          RECT play{r.left + card_w - d - ScaleX(8), r.top + cover_h - d - ScaleY(8), r.left + card_w - ScaleX(8),
                    r.top + cover_h - ScaleY(8)};
          if (message == WM_LBUTTONDOWN && c.ready && ::PtInRect(&play, content)) {
            track::PlayNextEpisode(c.anime_id);
          } else if (message == WM_LBUTTONDBLCLK || !c.ready || !::PtInRect(&play, content)) {
            if (message == WM_LBUTTONDOWN) DlgAnimePage.Open(c.anime_id);
          }
          return 0;
        }
      }
      return 0;
    }
    case WM_SETCURSOR: {
      POINT pt;
      ::GetCursorPos(&pt);
      ::ScreenToClient(hwnd, &pt);
      const POINT content{pt.x, pt.y + scroll_};
      for (auto& s : sections_)
        if (::PtInRect(&s.row, content) && !s.cards.empty()) {
          ::SetCursor(::LoadCursor(nullptr, IDC_HAND));
          return TRUE;
        }
      break;
    }
  }
  return ::DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace ui
