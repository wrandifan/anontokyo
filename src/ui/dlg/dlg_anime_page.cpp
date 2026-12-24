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
#include "ui/dlg/dlg_anime_page.h"

#include <windowsx.h>
#include <shellapi.h>

#include <algorithm>
#include <regex>

#include "base/format.h"
#include "base/gfx.h"
#include "base/string.h"
#include "media/anime_db.h"
#include "media/anime_item.h"
#include "media/anime_util.h"
#include "media/library/queue.h"
#include "taiga/settings.h"
#include "track/play.h"
#include "ui/dialog.h"
#include "ui/dlg/dlg_anime_info.h"
#include "ui/dlg/dlg_anime_list.h"
#include "ui/dlg/dlg_main.h"
#include "ui/dlg/dlg_library.h"
#include "taiga/resource.h"
#include "ui/resource.h"
#include "ui/translate.h"
#include "ui/ui.h"

#pragma comment(lib, "msimg32.lib")

namespace ui {

AnimePage DlgAnimePage;

namespace {

constexpr wchar_t kViewClass[] = L"AnontokyoAnimePage";
constexpr UINT_PTR kTimer = 1, kCoverTimer = 2;

std::wstring StripMarkup(std::wstring text) {
  static const std::wregex br(L"<br\\s*/?>", std::regex::icase), tags(L"<[^>]*>");
  text = std::regex_replace(text, br, L"\n");
  text = std::regex_replace(text, tags, L"");
  ReplaceString(text, L"&quot;", L"\"");
  ReplaceString(text, L"&amp;", L"&");
  ReplaceString(text, L"&#039;", L"'");
  ReplaceString(text, L"&lt;", L"<");
  ReplaceString(text, L"&gt;", L">");
  return text;
}

const wchar_t* StatusName(anime::MyStatus status) {
  switch (status) {
    case anime::MyStatus::Watching: return L"Watching";
    case anime::MyStatus::Completed: return L"Completed";
    case anime::MyStatus::OnHold: return L"On hold";
    case anime::MyStatus::Dropped: return L"Dropped";
    case anime::MyStatus::PlanToWatch: return L"Plan to watch";
    default: return L"Not on your list";
  }
}

std::wstring Join(const std::vector<std::wstring>& values, size_t limit = 8) {
  std::wstring out;
  for (size_t i = 0; i < values.size() && i < limit; ++i) out += (i ? L", " : L"") + values[i];
  return out;
}

COLORREF Blend(COLORREF a, COLORREF b, int percent_a) {
  const auto mix = [&](int x, int y) { return (x * percent_a + y * (100 - percent_a)) / 100; };
  return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)), mix(GetBValue(a), GetBValue(b)));
}

}  // namespace

bool AnimePage::IsOpen() const { return view_ && ::IsWindowVisible(view_); }

void AnimePage::Create() {
  if (view_) return;
  WNDCLASSW wc{};
  wc.style = CS_DBLCLKS;
  wc.lpfnWndProc = [](HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
    return DlgAnimePage.ViewProc(hwnd, message, wparam, lparam);
  };
  wc.hInstance = ::GetModuleHandleW(nullptr);
  wc.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
  wc.lpszClassName = kViewClass;
  ::RegisterClassW(&wc);
  view_ = ::CreateWindowExW(0, kViewClass, L"", WS_CHILD | WS_VSCROLL | WS_CLIPSIBLINGS, 0, 0, 10, 10,
                            DlgMain.GetWindowHandle(), nullptr, ::GetModuleHandleW(nullptr), nullptr);
  const int dpi = ::GetDeviceCaps(::GetDC(nullptr), LOGPIXELSY);
  const auto make = [dpi](int pt, int weight, const wchar_t* face) {
    return ::CreateFontW(-MulDiv(pt, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
  };
  font_ = make(9, FW_NORMAL, L"Segoe UI");
  bold_ = make(9, FW_SEMIBOLD, L"Segoe UI");
  small_ = make(8, FW_NORMAL, L"Segoe UI");
  heading_ = make(13, FW_SEMIBOLD, L"Segoe UI");
  title_ = make(22, FW_SEMIBOLD, L"Segoe UI");
  symbol_ = make(11, FW_NORMAL, L"Segoe UI Symbol");
}

void AnimePage::EnsureBackend() {
  if (!DlgAnime.IsWindow()) {
    DlgAnime.Create(IDD_ANIME_INFO, DlgMain.GetWindowHandle(), false);
    ::ShowWindow(DlgAnime.GetWindowHandle(), SW_HIDE);
  }
  if (hosted_ || !DlgAnime.IsWindow()) return;
  for (win::Dialog* page : {static_cast<win::Dialog*>(&DlgAnime.page_my_info), static_cast<win::Dialog*>(&DlgAnime.page_local_info),
                            static_cast<win::Dialog*>(&DlgAnime.page_songs_info)})
    if (page->IsWindow()) ::SetParent(page->GetWindowHandle(), view_);
  hosted_ = true;
}

void AnimePage::ApplyTab(int tab) {
  tab_ = std::clamp(tab, 0, 3);
  if (!DlgAnime.IsWindow()) return;
  static const AnimePageType kPages[] = {AnimePageType::SeriesInfo, AnimePageType::MyInfo, AnimePageType::LocalInfo, AnimePageType::Songs};
  DlgAnime.SetCurrentPage(kPages[tab_]);
  if (tab_ == 0)
    for (HWND w : {DlgAnime.page_my_info.GetWindowHandle(), DlgAnime.page_local_info.GetWindowHandle(), DlgAnime.page_songs_info.GetWindowHandle()})
      if (w && ::GetParent(w) == view_) ::ShowWindow(w, SW_HIDE);
  scroll_ = 0;
  if (view_) ::InvalidateRect(view_, nullptr, TRUE);
  DlgMain.navigation.UpdateCurrent();
}

// Puts the active legacy page into the area reserved for it (it scrolls with the rest of the page).
void AnimePage::MovePages() {
  if (!hosted_) return;
  HWND active = nullptr;
  if (tab_ == 1) active = DlgAnime.page_my_info.GetWindowHandle();
  else if (tab_ == 2) active = DlgAnime.page_local_info.GetWindowHandle();
  else if (tab_ == 3) active = DlgAnime.page_songs_info.GetWindowHandle();
  if (!active || ::GetParent(active) != view_) return;
  ::SetWindowPos(active, HWND_TOP, page_rect_.left, page_rect_.top - scroll_, page_rect_.right - page_rect_.left,
                 page_rect_.bottom - page_rect_.top, SWP_NOACTIVATE);
}

void AnimePage::Open(int anime_id, int playing_episode, int tab) {
  if (!anime::db.Find(anime_id)) return;
  Create();
  anime_id_ = anime_id;
  playing_ = playing_episode;
  scroll_ = 0;
  DlgAnimeList.DismissTooltips();
  // The list's hover popups float above anything drawn over it: take the list out of the way while the page is open
  if (DlgAnimeList.IsWindow() && DlgMain.navigation.GetCurrentPage() == kSidebarItemAnimeList) DlgAnimeList.Hide();
  EnsureBackend();
  if (DlgAnime.IsWindow()) {
    DlgAnime.SetCurrentId(anime_id);
    ::ShowWindow(DlgAnime.GetWindowHandle(), SW_HIDE);
  }
  ApplyTab(tab);
  ::SetWindowPos(view_, HWND_TOP, rect_.left, rect_.top, rect_.right - rect_.left, rect_.bottom - rect_.top, SWP_SHOWWINDOW);
  ::SetTimer(view_, kTimer, 5000, nullptr);
  ::InvalidateRect(view_, nullptr, TRUE);
  ::SetFocus(view_);
  DlgMain.navigation.Record();
}

void AnimePage::Back() {
  if (DlgMain.navigation.CanGoBack()) DlgMain.navigation.GoBack();
  else Close();
}

void AnimePage::Close() {
  if (!view_) return;
  ::KillTimer(view_, kTimer);
  if (hosted_)
    for (HWND w : {DlgAnime.page_my_info.GetWindowHandle(), DlgAnime.page_local_info.GetWindowHandle(), DlgAnime.page_songs_info.GetWindowHandle()})
      if (w) ::ShowWindow(w, SW_HIDE);
  ::ShowWindow(view_, SW_HIDE);
  if (DlgAnimeList.IsWindow() && DlgMain.navigation.GetCurrentPage() == kSidebarItemAnimeList) DlgAnimeList.Show();
}

void AnimePage::SetPosition(const RECT& rect) {
  rect_ = rect;
  if (IsOpen())
    ::SetWindowPos(view_, HWND_TOP, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, SWP_SHOWWINDOW);
}

void AnimePage::UpdateScrollbar(int client_height) {
  SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS};
  si.nMin = 0;
  si.nMax = std::max<int>(0, content_height_ - 1);
  si.nPage = client_height;
  scroll_ = std::clamp<int>(scroll_, 0, std::max<int>(0, content_height_ - client_height));
  si.nPos = scroll_;
  ::SetScrollInfo(view_, SB_VERT, &si, TRUE);
}

void AnimePage::Paint(HDC hdc, const RECT& client) {
  hits_.clear();
  const auto item = anime::db.Find(anime_id_);
  const bool dark = ui::dark::Enabled();
  const COLORREF back = dark ? RGB(32, 32, 32) : RGB(255, 255, 255);
  const COLORREF ink = dark ? RGB(236, 236, 236) : RGB(30, 30, 30);
  const COLORREF dim = dark ? RGB(160, 160, 165) : RGB(110, 110, 115);
  const COLORREF accent = ui::dark::Accent();
  const COLORREF panel = dark ? RGB(43, 43, 45) : RGB(240, 241, 244);
  {
    const HBRUSH b = ::CreateSolidBrush(back);
    ::FillRect(hdc, &client, b);
    ::DeleteObject(b);
  }
  ::SetBkMode(hdc, TRANSPARENT);
  if (!item) return;

  const int margin = ScaleX(28), cover_w = ScaleX(150), cover_h = ScaleY(214), top = ScaleY(56);
  const int width = client.right;
  const auto S = [&](const RECT& r) { RECT o = r; ::OffsetRect(&o, 0, -scroll_); return o; };

  // Cover and a wash of its colour behind the header
  base::Image* image = ui::image_db.GetImage(anime_id_);
  missing_cover_ = false;
  COLORREF tint = accent;
  if (image) {
    long r = 0, g = 0, b = 0;
    int n = 0;
    for (int ix = 1; ix <= 4; ++ix)
      for (int iy = 1; iy <= 4; ++iy) {
        const COLORREF c = ::GetPixel(image->dc.Get(), image->rect.Width() * ix / 5, image->rect.Height() * iy / 5);
        if (c == CLR_INVALID) continue;
        r += GetRValue(c); g += GetGValue(c); b += GetBValue(c); ++n;
      }
    if (n) tint = RGB(r / n, g / n, b / n);
  } else {
    ui::image_db.Load(anime_id_, true);
    missing_cover_ = true;
  }
  {
    const int wash_h = top + cover_h + ScaleY(40);
    TRIVERTEX v[2] = {{0, -scroll_, 0, 0, 0, 0}, {width, wash_h - scroll_, 0, 0, 0, 0}};
    const COLORREF c0 = Blend(tint, back, dark ? 45 : 35);
    v[0].Red = GetRValue(c0) << 8; v[0].Green = GetGValue(c0) << 8; v[0].Blue = GetBValue(c0) << 8;
    v[1].Red = GetRValue(back) << 8; v[1].Green = GetGValue(back) << 8; v[1].Blue = GetBValue(back) << 8;
    GRADIENT_RECT gr{0, 1};
    ::GradientFill(hdc, v, 2, &gr, 1, GRADIENT_FILL_RECT_V);
  }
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

  // Back
  {
    if (playing_ > 0) {
      RECT r{margin, ScaleY(12), margin + ScaleX(260), ScaleY(44)};
      text_at(L"\u25CF  NOW PLAYING \u00B7 Episode {}"_format(playing_), S(r), bold_, accent, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else {
      RECT r{margin, ScaleY(12), margin + ScaleX(84), ScaleY(44)};
      hits_.push_back({Hit::Back, r});
      const RECT s = S(r);
      fill_round(s, dark ? RGB(58, 58, 60) : RGB(228, 229, 233), ScaleX(16));
      text_at(L"\u2039  Back", s, bold_, ink, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
  }

  // Cover
  RECT cover{margin, top, margin + cover_w, top + cover_h};
  {
    const RECT s = S(cover);
    if (image) {
      ::SetStretchBltMode(hdc, HALFTONE);
      ::SetBrushOrgEx(hdc, 0, 0, nullptr);
      ::StretchBlt(hdc, s.left, s.top, cover_w, cover_h, image->dc.Get(), 0, 0, image->rect.Width(), image->rect.Height(), SRCCOPY);
    } else {
      fill_round(s, panel, 0);
    }
  }

  // Titles
  const int tx = cover.right + ScaleX(28), tw = std::max<int>(ScaleX(200), width - tx - margin);
  int y = top;
  const std::wstring title = anime::GetPreferredTitle(*item);
  {
    RECT r{tx, y, tx + tw, y + ScaleY(70)};
    RECT calc = r;
    ::SelectObject(hdc, title_);
    ::DrawTextW(hdc, title.c_str(), -1, &calc, DT_LEFT | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
    const int h = std::min<int>(calc.bottom - calc.top, ScaleY(74));
    r.bottom = r.top + h;
    text_at(title, S(r), title_, ink, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS);
    y += h + ScaleY(4);
  }
  {
    std::wstring alt = item->GetEnglishTitle(true);
    if (alt == title || alt.empty()) alt = item->GetJapaneseTitle();
    if (alt != title && !alt.empty()) {
      RECT r{tx, y, tx + tw, y + ScaleY(20)};
      text_at(alt, S(r), font_, dim, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
      y += ScaleY(24);
    }
  }
  y += ScaleY(6);

  // Pills
  {
    std::vector<std::wstring> pills;
    const auto type = ui::TranslateType(item->GetType());
    if (!type.empty()) pills.push_back(type);
    if (!item->GetDateStart().empty()) pills.push_back(item->GetDateStart().to_string().substr(0, 4));
    if (item->GetEpisodeCount() > 0) pills.push_back(L"{} eps"_format(item->GetEpisodeCount()));
    switch (item->GetAiringStatus()) {
      case anime::SeriesStatus::Airing: pills.push_back(L"Airing"); break;
      case anime::SeriesStatus::FinishedAiring: pills.push_back(L"Finished"); break;
      case anime::SeriesStatus::NotYetAired: pills.push_back(L"Not yet aired"); break;
      default: break;
    }
    if (item->GetScore() > 0) pills.push_back(L"\u2605 {:.1f}"_format(item->GetScore()));
    int x = tx;
    ::SelectObject(hdc, small_);
    for (const auto& p : pills) {
      SIZE sz{};
      ::GetTextExtentPoint32W(hdc, p.c_str(), static_cast<int>(p.size()), &sz);
      RECT r{x, y, x + sz.cx + ScaleX(20), y + ScaleY(24)};
      if (r.right > tx + tw) { x = tx; y += ScaleY(30); r = {x, y, x + sz.cx + ScaleX(20), y + ScaleY(24)}; }
      const RECT s = S(r);
      fill_round(s, dark ? RGB(62, 62, 66) : RGB(224, 226, 231), ScaleX(24));
      text_at(p, s, small_, ink, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      x = r.right + ScaleX(6);
    }
    y += ScaleY(40);
  }

  // Buttons
  const int progress = item->GetMyLastWatchedEpisode();
  const int next_ep = progress + 1;
  const bool can_play = item->IsEpisodeAvailable(next_ep);
  {
    int x = tx;
    const auto button = [&](Hit::Kind kind, const std::wstring& label, bool primary, bool enabled) {
      SIZE sz{};
      ::SelectObject(hdc, bold_);
      ::GetTextExtentPoint32W(hdc, label.c_str(), static_cast<int>(label.size()), &sz);
      RECT r{x, y, x + sz.cx + ScaleX(36), y + ScaleY(34)};
      if (enabled) hits_.push_back({kind, r, 0});
      const RECT s = S(r);
      fill_round(s, primary ? (enabled ? accent : (dark ? RGB(70, 70, 74) : RGB(210, 212, 218)))
                            : (dark ? RGB(58, 58, 60) : RGB(228, 229, 233)), ScaleX(34));
      text_at(label, s, bold_, primary && enabled ? RGB(255, 255, 255) : (enabled ? ink : dim), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      x = r.right + ScaleX(10);
    };
    const int total = item->GetEpisodeCount();
    if (total > 0 && next_ep > total) button(Hit::Play, L"\u25B6  Watched all", true, false);
    else if (can_play) button(Hit::Play, L"\u25B6  Play episode {}"_format(next_ep), true, true);
    else button(Hit::Play, L"Episode {} not on disk"_format(next_ep), true, false);
    button(Hit::Folder, L"Browse files", false, !item->GetFolder().empty());
    button(Hit::Edit, L"Edit list entry", false, true);
    y += ScaleY(34);
  }

  y = std::max<int>(y, cover.bottom) + ScaleY(28);

  // Tabs: overview, my list, local, songs
  {
    static const wchar_t* kTabs[] = {L"Overview", L"My list", L"Local files", L"Songs"};
    int tx2 = margin;
    for (int i = 0; i < 4; ++i) {
      SIZE sz{};
      ::SelectObject(hdc, bold_);
      ::GetTextExtentPoint32W(hdc, kTabs[i], static_cast<int>(wcslen(kTabs[i])), &sz);
      RECT r{tx2, y, tx2 + sz.cx + ScaleX(32), y + ScaleY(32)};
      hits_.push_back({Hit::Tab, r, i});
      const RECT s = S(r);
      if (i == tab_) fill_round(s, accent, ScaleX(32));
      text_at(kTabs[i], s, bold_, i == tab_ ? RGB(255, 255, 255) : ink, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      tx2 = r.right + ScaleX(6);
    }
    if ((tab_ == 1 || tab_ == 2) && item->IsInList()) {
      const std::wstring label = L"Save changes";
      SIZE sz{};
      ::SelectObject(hdc, bold_);
      ::GetTextExtentPoint32W(hdc, label.c_str(), static_cast<int>(label.size()), &sz);
      RECT r{width - margin - sz.cx - ScaleX(36), y, width - margin, y + ScaleY(32)};
      hits_.push_back({Hit::Save, r, 0});
      const RECT s = S(r);
      fill_round(s, dark ? RGB(58, 58, 60) : RGB(228, 229, 233), ScaleX(32));
      text_at(label, s, bold_, ink, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    y += ScaleY(48);
  }
  if (tab_ != 0) {  // the older pages (list entry, local files, songs) live in this area
    page_rect_ = {margin, y, width - margin, y + std::max<int>(ScaleY(430), client.bottom - y - ScaleY(10))};
    content_height_ = page_rect_.bottom + ScaleY(20);
    UpdateScrollbar(client.bottom);
    MovePages();
    return;
  }

  // Two columns: episodes, and details
  const bool wide = width > ScaleX(820);
  const int side_w = wide ? ScaleX(320) : width - 2 * margin;
  const int list_w = wide ? width - 2 * margin - side_w - ScaleX(32) : width - 2 * margin;
  const int list_x = margin, side_x = wide ? margin + list_w + ScaleX(32) : margin;

  // Episodes
  const int aired = item->GetLastAiredEpisodeNumber();
  int count = item->GetEpisodeCount();
  if (count <= 0) count = std::max({item->GetAvailableEpisodeCount(), progress, aired, 1});
  count = std::min(count, 400);
  int list_bottom;
  {
    RECT hr{list_x, y, list_x + list_w, y + ScaleY(30)};
    text_at(L"Episodes", S(hr), heading_, ink, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    int on_disk = 0;
    for (int n = 1; n <= count; ++n) on_disk += item->IsEpisodeAvailable(n) ? 1 : 0;
    const std::wstring summary = L"{} of {} on disk · watched {}"_format(on_disk, count, progress);
    text_at(summary, S(hr), small_, dim, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    // Progress bar: how much of the series you have watched
    {
      RECT bar{list_x, y + ScaleY(34), list_x + list_w, y + ScaleY(40)};
      const RECT sb = S(bar);
      fill_round(sb, dark ? RGB(58, 58, 60) : RGB(222, 224, 229), ScaleY(6));
      const int filled = count > 0 ? std::min(list_w, list_w * std::min(progress, count) / count) : 0;
      if (filled > 0) {
        RECT f = sb;
        f.right = f.left + std::max<int>(filled, ScaleX(6));
        fill_round(f, RGB(80, 190, 100), ScaleY(6));
      }
    }
    int ry = y + ScaleY(52);
    const int row_h = ScaleY(36);
    for (int n = 1; n <= count; ++n) {
      RECT r{list_x, ry, list_x + list_w, ry + row_h - ScaleY(3)};
      const RECT s = S(r);
      const bool have = item->IsEpisodeAvailable(n);
      const bool watched = n <= progress;
      const bool unaired = item->GetAiringStatus() == anime::SeriesStatus::Airing && aired > 0 && n > aired;
      if (s.bottom > 0 && s.top < client.bottom) {
        const bool up_next = n == progress + 1 && !watched;
        if (item->IsInList()) {  // click the circle: mark watched up to here (or step back)
          RECT circle_hit{list_x + ScaleX(6), ry, list_x + ScaleX(40), ry + row_h - ScaleY(3)};
          hits_.push_back({Hit::MarkEpisode, circle_hit, n});
        }
        fill_round(s, n == playing_ ? Blend(accent, panel, 28) : panel, ScaleX(10));
        // watched / up next / not watched indicator
        {
          const int d = ScaleX(18);
          RECT c{s.left + ScaleX(12), (s.top + s.bottom - d) / 2, s.left + ScaleX(12) + d, (s.top + s.bottom + d) / 2};
          if (watched) {
            fill_round(c, RGB(80, 190, 100), 0, true);
            text_at(L"\u2713", c, small_, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
          } else {
            fill_round(c, up_next ? accent : (dark ? RGB(80, 80, 84) : RGB(190, 192, 198)), 0, true);
            RECT inner = c;
            ::InflateRect(&inner, -ScaleX(2), -ScaleX(2));
            fill_round(inner, n == playing_ ? Blend(accent, panel, 28) : panel, 0, true);
            if (up_next) text_at(L"\u25B8", c, small_, accent, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
          }
        }
        text_at(std::to_wstring(n), RECT{s.left + ScaleX(40), s.top, s.left + ScaleX(76), s.bottom}, bold_, dim, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        std::wstring label = L"Episode " + std::to_wstring(n);
        if (unaired) label += L"  (not aired yet)";
        text_at(label, RECT{s.left + ScaleX(78), s.top, s.right - ScaleX(150), s.bottom}, up_next ? bold_ : font_,
                up_next ? ink : ((have || watched) ? ink : dim), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (n == playing_) text_at(L"Playing", RECT{s.right - ScaleX(150), s.top, s.right - ScaleX(44), s.bottom}, bold_, accent, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        else if (have) text_at(L"\u25B6  On disk", RECT{s.right - ScaleX(150), s.top, s.right - ScaleX(44), s.bottom}, small_, accent, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        else if (!unaired) text_at(L"missing", RECT{s.right - ScaleX(150), s.top, s.right - ScaleX(44), s.bottom}, small_, dim, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
      }
      if (have) hits_.push_back({Hit::Episode, r, n});
      ry += row_h;
    }
    list_bottom = ry;
  }

  // Details column
  int sy = wide ? y : list_bottom + ScaleY(24);
  {
    const auto heading = [&](const wchar_t* text) {
      RECT r{side_x, sy, side_x + side_w, sy + ScaleY(30)};
      text_at(text, S(r), heading_, ink, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
      sy += ScaleY(34);
    };
    const auto line = [&](const std::wstring& key, const std::wstring& value) {
      if (value.empty()) return;
      RECT k{side_x, sy, side_x + ScaleX(100), sy + ScaleY(20)};
      text_at(key, S(k), font_, dim, DT_LEFT | DT_SINGLELINE);
      RECT v{side_x + ScaleX(104), sy, side_x + side_w, sy + ScaleY(200)};
      RECT calc = v;
      ::SelectObject(hdc, font_);
      ::DrawTextW(hdc, value.c_str(), -1, &calc, DT_LEFT | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
      v.bottom = v.top + (calc.bottom - calc.top);
      text_at(value, S(v), font_, ink, DT_LEFT | DT_WORDBREAK);
      sy += std::max<int>(ScaleY(22), calc.bottom - calc.top + ScaleY(4));
    };
    heading(L"Your list");
    if (item->IsInList()) {
      // Status pills
      {
        static const anime::MyStatus kStatuses[] = {anime::MyStatus::Watching, anime::MyStatus::Completed, anime::MyStatus::OnHold,
                                                    anime::MyStatus::Dropped, anime::MyStatus::PlanToWatch};
        int px = side_x, py = sy;
        for (const auto st : kStatuses) {
          const std::wstring label = StatusName(st);
          SIZE sz{};
          ::SelectObject(hdc, small_);
          ::GetTextExtentPoint32W(hdc, label.c_str(), static_cast<int>(label.size()), &sz);
          RECT pr{px, py, px + sz.cx + ScaleX(22), py + ScaleY(26)};
          if (pr.right > side_x + side_w) { px = side_x; py += ScaleY(32); pr = {px, py, px + sz.cx + ScaleX(22), py + ScaleY(26)}; }
          hits_.push_back({Hit::SetStatus, pr, static_cast<int>(st)});
          const bool on = item->GetMyStatus() == st;
          const RECT ps = S(pr);
          fill_round(ps, on ? accent : (dark ? RGB(58, 58, 60) : RGB(228, 229, 233)), ScaleX(26));
          text_at(label, ps, small_, on ? RGB(255, 255, 255) : ink, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
          px = pr.right + ScaleX(6);
        }
        sy = py + ScaleY(36);
      }
      // Stepper rows: progress and score
      const auto stepper = [&](const wchar_t* key, const std::wstring& value, Hit::Kind kind, bool show_buttons) {
        RECT k{side_x, sy, side_x + ScaleX(100), sy + ScaleY(28)};
        text_at(key, S(k), font_, dim, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        int bx = side_x + ScaleX(104);
        const auto round_button = [&](const wchar_t* glyph, int direction) {
          RECT b{bx, sy, bx + ScaleX(28), sy + ScaleY(28)};
          if (show_buttons) hits_.push_back({kind, b, direction});
          const RECT bs = S(b);
          fill_round(bs, dark ? RGB(58, 58, 60) : RGB(228, 229, 233), 0, true);
          text_at(glyph, bs, bold_, show_buttons ? ink : dim, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
          bx = b.right + ScaleX(8);
        };
        round_button(L"\u2212", -1);
        SIZE sz{};
        ::SelectObject(hdc, bold_);
        ::GetTextExtentPoint32W(hdc, value.c_str(), static_cast<int>(value.size()), &sz);
        const int vw = std::max<int>(sz.cx, ScaleX(54));
        RECT v{bx, sy, bx + vw, sy + ScaleY(28)};
        text_at(value, S(v), bold_, ink, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        bx += vw + ScaleX(8);
        round_button(L"+", 1);
        sy += ScaleY(36);
      };
      stepper(L"Progress", item->GetEpisodeCount() > 0 ? L"{} / {}"_format(progress, item->GetEpisodeCount()) : std::to_wstring(progress),
              Hit::ProgressStep, true);
      const int score = item->GetMyScore();
      stepper(L"Score", score > 0 ? L"{} / 10"_format(score) : L"not rated", Hit::ScoreStep, score <= 10);
      line(L"Lists", Join(item->GetMyCustomLists()));
    } else {
      line(L"Status", StatusName(item->GetMyStatus()));
    }
    sy += ScaleY(14);
    heading(L"About");
    line(L"Genres", Join(item->GetGenres()));
    line(L"Studio", Join(item->GetStudios(), 4));
    if (!item->GetDateStart().empty()) line(L"Started", item->GetDateStart().to_string());
    if (item->GetEpisodeLength() > 0) line(L"Length", L"{} min per episode"_format(item->GetEpisodeLength()));
    const auto synopsis = StripMarkup(item->GetSynopsis());
    if (!synopsis.empty()) {
      sy += ScaleY(10);
      heading(L"Synopsis");
      RECT v{side_x, sy, side_x + side_w, sy + ScaleY(1000)};
      RECT calc = v;
      ::SelectObject(hdc, font_);
      ::DrawTextW(hdc, synopsis.c_str(), -1, &calc, DT_LEFT | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
      v.bottom = v.top + (calc.bottom - calc.top);
      text_at(synopsis, S(v), font_, dim, DT_LEFT | DT_WORDBREAK);
      sy += (calc.bottom - calc.top) + ScaleY(10);
    }
  }
  content_height_ = std::max(list_bottom, sy) + ScaleY(30);
  UpdateScrollbar(client.bottom);
  if (missing_cover_) ::SetTimer(view_, kCoverTimer, 2000, nullptr);
}

// After a list change: refresh the other views that show the entry.
void AnimePage::NotifyListChanged(int anime_id) {
  DlgAnimeList.RefreshListItem(anime_id);
  DlgAnimeList.RefreshTabs();
  if (view_) ::InvalidateRect(view_, nullptr, FALSE);
}

LRESULT AnimePage::ViewProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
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
      scroll_ -= GET_WHEEL_DELTA_WPARAM(wparam) * ScaleY(60) / WHEEL_DELTA;
      scroll_ = std::max(0, scroll_);
      ::InvalidateRect(hwnd, nullptr, FALSE);
      return 0;
    case WM_KEYDOWN:
      if ((wparam == VK_ESCAPE || wparam == VK_BROWSER_BACK) && playing_ == 0) Back();
      return 0;
    case WM_XBUTTONUP:
      if (HIWORD(wparam) == XBUTTON2) DlgMain.navigation.GoForward();
      else if (playing_ == 0) Back();
      return TRUE;
    case WM_LBUTTONDOWN: {
      ::SetFocus(hwnd);
      const POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) + scroll_};
      for (const auto& hit : hits_) {
        if (!::PtInRect(&hit.rect, pt)) continue;
        const int id = anime_id_;
        switch (hit.kind) {
          case Hit::Back: Back(); break;
          case Hit::Play: track::PlayNextEpisode(id); break;
          case Hit::Episode: track::PlayEpisode(id, hit.value); break;
          case Hit::Edit: ApplyTab(1); break;
          case Hit::Tab: ApplyTab(hit.value); break;
          case Hit::SetStatus: {
            library::QueueItem q;
            q.anime_id = id;
            q.mode = library::QueueItemMode::Update;
            q.status = static_cast<anime::MyStatus>(hit.value);
            library::queue.Add(q);
            NotifyListChanged(id);
            break;
          }
          case Hit::ProgressStep: case Hit::MarkEpisode: {
            const auto item = anime::db.Find(id);
            if (!item) break;
            int target = item->GetMyLastWatchedEpisode();
            if (hit.kind == Hit::ProgressStep) target += hit.value;
            else target = hit.value > target ? hit.value : hit.value - 1;  // the last watched one steps back
            const int total = item->GetEpisodeCount();
            if (target < 0 || (total > 0 && target > total) || target == item->GetMyLastWatchedEpisode()) break;
            library::QueueItem q;
            q.anime_id = id;
            q.mode = library::QueueItemMode::Update;
            q.episode = target;
            library::queue.Add(q);
            NotifyListChanged(id);
            break;
          }
          case Hit::ScoreStep: {
            const auto item = anime::db.Find(id);
            if (!item) break;
            const int target = std::clamp(item->GetMyScore() + hit.value, 0, 10);
            if (target == item->GetMyScore()) break;
            library::QueueItem q;
            q.anime_id = id;
            q.mode = library::QueueItemMode::Update;
            q.score = target;
            library::queue.Add(q);
            NotifyListChanged(id);
            break;
          }
          case Hit::Save: {
            const bool ok = DlgAnime.page_my_info.Save() && DlgAnime.page_local_info.Save();
            if (ok) ::InvalidateRect(hwnd, nullptr, FALSE);
            break;
          }
          case Hit::Folder:
            if (const auto item = anime::db.Find(id)) {
              const std::wstring folder = item->GetFolder();
              // inside a library folder: browse it here; otherwise Explorer
              if (DlgLibrary.OpenPath(folder)) {
                Close();
                DlgMain.navigation.SetCurrentPage(kSidebarItemLibrary);
              } else {
                ::ShellExecuteW(nullptr, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
              }
            }
            break;
        }
        return 0;
      }
      return 0;
    }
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

}  // namespace ui
