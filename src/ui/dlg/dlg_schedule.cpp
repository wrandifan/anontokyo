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
#include "ui/dlg/dlg_schedule.h"

#include <windows.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <urlmon.h>

#include <algorithm>
#include <filesystem>
#include <thread>

#include "base/file.h"
#include "base/format.h"
#include "base/guarded_thread.h"
#include "base/gfx.h"
#include "base/json.h"
#include "base/string.h"
#include "media/anime_db.h"
#include "media/anime_item.h"
#include "media/anime_util.h"
#include "organize/text.h"
#include "sync/sync.h"
#include "taiga/path.h"
#include "taiga/resource.h"
#include "ui/command.h"
#include "ui/menu.h"
#include "ui/dlg/dlg_anime_list.h"
#include "ui/dialog.h"
#include "ui/dlg/dlg_main.h"
#include "ui/dlg/dlg_anime_page.h"
#include "ui/hato.h"
#include "ui/resource.h"
#include "ui/tasks.h"
#include "ui/ui.h"

#pragma comment(lib, "urlmon.lib")

namespace ui {

ScheduleDialog DlgSchedule;

namespace {

namespace fs = std::filesystem;

constexpr wchar_t kViewClass[] = L"AnontokyoScheduleView";
constexpr UINT_PTR kClockTimer = 1;
constexpr UINT_PTR kOpenTimer = 2;
constexpr int kCacheMinutes = 180;

std::wstring DataPath(const wchar_t* name) { return taiga::GetPath(taiga::Path::Data) + name; }

// Monday 00:00 (local time) of the week `offset` weeks from this one
std::time_t WeekStart(int offset) {
  std::time_t now = std::time(nullptr);
  std::tm tm{};
  localtime_s(&tm, &now);
  tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
  tm.tm_mday += -((tm.tm_wday + 6) % 7) + 7 * offset;
  tm.tm_isdst = -1;
  return std::mktime(&tm);
}

std::wstring FormatTime(std::time_t t, const wchar_t* format) {
  std::tm tm{};
  localtime_s(&tm, &t);
  wchar_t buffer[64];
  std::wcsftime(buffer, std::size(buffer), format, &tm);
  return buffer;
}

std::wstring Countdown(std::time_t at, std::time_t now) {
  const long long diff = static_cast<long long>(at) - now;
  if (diff <= 0) return L"aired";
  const long long d = diff / 86400, h = (diff % 86400) / 3600, m = (diff % 3600) / 60;
  if (d > 0) return L"in {}d {}h"_format(d, h);
  if (h > 0) return L"in {}h {}m"_format(h, m);
  return L"in {}m"_format(std::max<long long>(m, 1));
}

COLORREF StatusColor(anime::MyStatus status) {
  switch (status) {
    case anime::MyStatus::Watching: return RGB(76, 175, 80);
    case anime::MyStatus::PlanToWatch: return RGB(66, 133, 244);
    case anime::MyStatus::Completed: return RGB(150, 150, 150);
    case anime::MyStatus::OnHold: return RGB(240, 180, 40);
    case anime::MyStatus::Dropped: return RGB(220, 80, 80);
    default: return CLR_INVALID;
  }
}

fs::path CoverDir() { return fs::path(DataPath(L"schedule")) / L"covers"; }

// Covers come from the schedule data; fetch them only over HTTPS from AniList.
bool IsAniListUrl(const std::string& url) {
  const std::string scheme = "https://";
  if (url.compare(0, scheme.size(), scheme) != 0) return false;
  const auto end = url.find_first_of("/?#\\", scheme.size());
  if (end == std::string::npos || url[end] != '/') return false;
  const auto host = url.substr(scheme.size(), end - scheme.size());
  if (host.find_first_of("@:%") != std::string::npos) return false;
  const std::string domain = ".anilist.co";
  return host == "anilist.co" ||
         (host.size() > domain.size() && host.compare(host.size() - domain.size(), domain.size(), domain) == 0);
}

}  // namespace

BOOL ScheduleDialog::OnInitDialog() {
  static bool registered = false;
  if (!registered) {
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = [](HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
      return DlgSchedule.ViewProc(hwnd, message, wparam, lparam);
    };
    wc.hInstance = ::GetModuleHandleW(nullptr);
    wc.hCursor = ::LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = kViewClass;
    ::RegisterClassW(&wc);
    registered = true;
  }
  view_ = ::CreateWindowExW(0, kViewClass, L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | WS_CLIPSIBLINGS, 0, 0, 10, 10,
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
  symbol_ = make(10, FW_BOLD, L"Segoe UI Symbol");

  LoadFilters();
  ::SetTimer(view_, kClockTimer, 60 * 1000, nullptr);
  LoadWeek(false);
  return TRUE;
}

INT_PTR ScheduleDialog::DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
  if ((uMsg == WM_MOUSEWHEEL || uMsg == WM_MOUSEHWHEEL) && view_)
    return ::SendMessageW(view_, uMsg, wParam, lParam);
  return DialogProcDefault(hwnd, uMsg, wParam, lParam);
}

BOOL ScheduleDialog::OnCommand(WPARAM wParam, LPARAM lParam) {
  switch (LOWORD(wParam)) {
    case IDC_BUTTON_SCHEDULE_PREV:
      --week_offset_;
      LoadWeek(false);
      return TRUE;
    case IDC_BUTTON_SCHEDULE_NEXT:
      ++week_offset_;
      LoadWeek(false);
      return TRUE;
    case IDC_BUTTON_SCHEDULE_TODAY:
      week_offset_ = 0;
      LoadWeek(false);
      return TRUE;
    case IDC_BUTTON_SCHEDULE_REFRESH:
      LoadWeek(true);
      return TRUE;
    case IDC_CHECK_SCHEDULE_WATCHING:
    case IDC_CHECK_SCHEDULE_PLANNING:
    case IDC_CHECK_SCHEDULE_OTHER:
    case IDC_CHECK_SCHEDULE_NOTLIST:
    case IDC_CHECK_SCHEDULE_HIDEHAVE:
    case IDC_CHECK_SCHEDULE_TV:
    case IDC_CHECK_SCHEDULE_ONA:
    case IDC_CHECK_SCHEDULE_MOVIE:
    case IDC_CHECK_SCHEDULE_SHORT:
    case IDC_CHECK_SCHEDULE_PREMIERE:
    case IDC_CHECK_SCHEDULE_HIDEAIRED:
    case IDC_CHECK_SCHEDULE_JP:
    case IDC_CHECK_SCHEDULE_CN:
    case IDC_CHECK_SCHEDULE_KR:
    case IDC_CHECK_SCHEDULE_OTHERCC:
      SaveFilters();
      Rebuild();
      return TRUE;
    case IDC_EDIT_SCHEDULE_SEARCH:
      if (HIWORD(wParam) == EN_CHANGE) {
        scroll_ = 0;
        Rebuild();
      }
      return TRUE;
  }
  return FALSE;
}

void ScheduleDialog::OnSize(UINT uMsg, UINT nType, SIZE size) {
  if (uMsg != WM_SIZE) return;
  const int margin = ScaleX(4), height = ScaleY(24), row2 = margin + height + margin;
  int x = margin;
  const struct { int id, width; } buttons[] = {{IDC_BUTTON_SCHEDULE_PREV, 30}, {IDC_BUTTON_SCHEDULE_TODAY, 100},
                                               {IDC_BUTTON_SCHEDULE_NEXT, 30}, {IDC_BUTTON_SCHEDULE_REFRESH, 70}};
  for (const auto& b : buttons) {
    ::SetWindowPos(GetDlgItem(b.id), nullptr, x, margin, ScaleX(b.width), height, SWP_NOZORDER);
    x += ScaleX(b.width) + margin;
  }
  ::SetWindowPos(GetDlgItem(IDC_STATIC_SCHEDULE_WEEK), nullptr, x + margin, margin + ScaleY(5), ScaleX(190), height, SWP_NOZORDER);
  x += ScaleX(190) + 2 * margin;
  ::SetWindowPos(GetDlgItem(IDC_STATIC_SCHEDULE_STATUS), nullptr, x, margin + ScaleY(5), std::max<int>(0, size.cx - x - margin), height, SWP_NOZORDER);

  x = margin;
  const struct { int id, width; } checks[] = {{IDC_CHECK_SCHEDULE_WATCHING, 80}, {IDC_CHECK_SCHEDULE_PLANNING, 100},
                                              {IDC_CHECK_SCHEDULE_OTHER, 130}, {IDC_CHECK_SCHEDULE_NOTLIST, 110},
                                              {IDC_CHECK_SCHEDULE_HIDEHAVE, 190}};
  for (const auto& c : checks) {
    ::SetWindowPos(GetDlgItem(c.id), nullptr, x, row2, ScaleX(c.width), ScaleY(16), SWP_NOZORDER);
    x += ScaleX(c.width) + margin;
  }
  const int row3 = row2 + ScaleY(16) + margin;
  ::SetWindowPos(GetDlgItem(IDC_EDIT_SCHEDULE_SEARCH), nullptr, margin, row3, ScaleX(170), ScaleY(20), SWP_NOZORDER);
  x = margin + ScaleX(170) + margin;
  const struct { int id, width; } formats[] = {{IDC_CHECK_SCHEDULE_TV, 45}, {IDC_CHECK_SCHEDULE_ONA, 130}, {IDC_CHECK_SCHEDULE_MOVIE, 70},
                                               {IDC_CHECK_SCHEDULE_SHORT, 65}, {IDC_CHECK_SCHEDULE_PREMIERE, 150}, {IDC_CHECK_SCHEDULE_HIDEAIRED, 130}};
  for (const auto& c : formats) {
    ::SetWindowPos(GetDlgItem(c.id), nullptr, x, row3 + ScaleY(2), ScaleX(c.width), ScaleY(16), SWP_NOZORDER);
    x += ScaleX(c.width) + margin;
  }
  const int row4 = row3 + ScaleY(20) + margin;
  ::SetWindowPos(GetDlgItem(IDC_STATIC), nullptr, margin, row4 + ScaleY(2), ScaleX(110), ScaleY(16), SWP_NOZORDER);
  x = margin + ScaleX(110);
  const struct { int id, width; } countries[] = {{IDC_CHECK_SCHEDULE_JP, 65}, {IDC_CHECK_SCHEDULE_CN, 65}, {IDC_CHECK_SCHEDULE_KR, 65}, {IDC_CHECK_SCHEDULE_OTHERCC, 70}};
  for (const auto& c : countries) {
    ::SetWindowPos(GetDlgItem(c.id), nullptr, x, row4 + ScaleY(2), ScaleX(c.width), ScaleY(16), SWP_NOZORDER);
    x += ScaleX(c.width) + margin;
  }
  const int top = row4 + ScaleY(20) + margin;
  ::SetWindowPos(view_, nullptr, 0, top, size.cx, std::max<int>(0, size.cy - top), SWP_NOZORDER);
}

void ScheduleDialog::LoadFilters() {
  bool watching = true, planning = true, other = true, notlist = false, hide = false;
  bool tv = true, ona = true, movie = true, shorts = true, premiere = false, hide_aired = false;
  bool jp = true, cn = true, kr = true, other_cc = true;
  std::string content;
  Json json;
  if (ReadFromFile(DataPath(L"schedule_filters.json"), content) && JsonParseString(content, json) && json.is_object()) {
    watching = json.value("watching", watching);
    planning = json.value("planning", planning);
    other = json.value("other", other);
    notlist = json.value("notlist", notlist);
    hide = json.value("hide_have", hide);
    tv = json.value("tv", tv); ona = json.value("ona", ona); movie = json.value("movie", movie);
    shorts = json.value("short", shorts); premiere = json.value("premiere", premiere);
    hide_aired = json.value("hide_aired", hide_aired);
    jp = json.value("jp", jp); cn = json.value("cn", cn); kr = json.value("kr", kr);
    other_cc = json.value("other_cc", other_cc);
  }
  CheckDlgButton(IDC_CHECK_SCHEDULE_WATCHING, watching);
  CheckDlgButton(IDC_CHECK_SCHEDULE_PLANNING, planning);
  CheckDlgButton(IDC_CHECK_SCHEDULE_OTHER, other);
  CheckDlgButton(IDC_CHECK_SCHEDULE_NOTLIST, notlist);
  CheckDlgButton(IDC_CHECK_SCHEDULE_HIDEHAVE, hide);
  CheckDlgButton(IDC_CHECK_SCHEDULE_TV, tv);
  CheckDlgButton(IDC_CHECK_SCHEDULE_ONA, ona);
  CheckDlgButton(IDC_CHECK_SCHEDULE_MOVIE, movie);
  CheckDlgButton(IDC_CHECK_SCHEDULE_SHORT, shorts);
  CheckDlgButton(IDC_CHECK_SCHEDULE_PREMIERE, premiere);
  CheckDlgButton(IDC_CHECK_SCHEDULE_HIDEAIRED, hide_aired);
  CheckDlgButton(IDC_CHECK_SCHEDULE_JP, jp);
  CheckDlgButton(IDC_CHECK_SCHEDULE_CN, cn);
  CheckDlgButton(IDC_CHECK_SCHEDULE_KR, kr);
  CheckDlgButton(IDC_CHECK_SCHEDULE_OTHERCC, other_cc);
  ::SendMessage(GetDlgItem(IDC_EDIT_SCHEDULE_SEARCH), EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Search titles"));
}

void ScheduleDialog::SaveFilters() const {
  Json json = Json::object();
  json["watching"] = ::IsDlgButtonChecked(GetWindowHandle(), IDC_CHECK_SCHEDULE_WATCHING) != 0;
  json["planning"] = ::IsDlgButtonChecked(GetWindowHandle(), IDC_CHECK_SCHEDULE_PLANNING) != 0;
  json["other"] = ::IsDlgButtonChecked(GetWindowHandle(), IDC_CHECK_SCHEDULE_OTHER) != 0;
  json["notlist"] = ::IsDlgButtonChecked(GetWindowHandle(), IDC_CHECK_SCHEDULE_NOTLIST) != 0;
  json["hide_have"] = ::IsDlgButtonChecked(GetWindowHandle(), IDC_CHECK_SCHEDULE_HIDEHAVE) != 0;
  const auto on = [this](int id) { return ::IsDlgButtonChecked(GetWindowHandle(), id) != 0; };
  json["tv"] = on(IDC_CHECK_SCHEDULE_TV);
  json["ona"] = on(IDC_CHECK_SCHEDULE_ONA);
  json["movie"] = on(IDC_CHECK_SCHEDULE_MOVIE);
  json["short"] = on(IDC_CHECK_SCHEDULE_SHORT);
  json["premiere"] = on(IDC_CHECK_SCHEDULE_PREMIERE);
  json["hide_aired"] = on(IDC_CHECK_SCHEDULE_HIDEAIRED);
  json["jp"] = on(IDC_CHECK_SCHEDULE_JP);
  json["cn"] = on(IDC_CHECK_SCHEDULE_CN);
  json["kr"] = on(IDC_CHECK_SCHEDULE_KR);
  json["other_cc"] = on(IDC_CHECK_SCHEDULE_OTHERCC);
  SaveToFile(json.dump(1), DataPath(L"schedule_filters.json"));
}

void ScheduleDialog::UpdateWeekLabel() {
  const auto last = week_end_ - 12 * 3600;
  std::wstring text = FormatTime(week_start_, L"%d %b") + L" - " + FormatTime(last, L"%d %b %Y");
  if (week_offset_ == 0) text += L"  (this week)";
  SetDlgItemText(IDC_STATIC_SCHEDULE_WEEK, text.c_str());
}

// Loads the cached week if it is recent, otherwise asks AniList.
void ScheduleDialog::LoadWeek(bool force) {
  week_start_ = WeekStart(week_offset_);
  week_end_ = WeekStart(week_offset_ + 1);
  UpdateWeekLabel();
  scroll_ = 0;

  const auto cache_file = DataPath(L"schedule_cache.json");
  if (!force) {
    std::string content;
    Json json;
    if (ReadFromFile(cache_file, content) && JsonParseString(content, json) && json.is_object() &&
        json.value("v", 1) == 2 && json.value("week", 0LL) == static_cast<long long>(week_start_) &&
        std::time(nullptr) - json.value("fetched", 0LL) < kCacheMinutes * 60 && json.contains("entries")) {
      all_.clear();
      for (const auto& e : json["entries"]) {
        organize::Airing a;
        a.media_id = e.value("id", 0);
        a.episode = e.value("ep", 0);
        a.airing_at = e.value("at", 0LL);
        a.format = e.value("fmt", "");
        a.country = e.value("cc", "");
        a.cover_url = e.value("cover", "");
        a.title_romaji = StrToWstr(e.value("romaji", ""));
        a.title_english = StrToWstr(e.value("english", ""));
        all_.push_back(std::move(a));
      }
      SetDlgItemText(IDC_STATIC_SCHEDULE_STATUS, L"From the saved schedule (Refresh to update).");
      return Rebuild();
    }
  }

  all_.clear();
  Rebuild();
  loading_ = true;
  const int token = ++load_token_;
  const long long from = week_start_ - 1, to = week_end_;
  const auto week = week_start_;
  SetDlgItemText(IDC_STATIC_SCHEDULE_STATUS, L"Loading the schedule from AniList...");
  SetTask(L"schedule", L"Schedule: loading from AniList...");
  base::GuardedThread([this, token, from, to, week, cache_file]() {
    std::wstring error;
    auto result = organize::FetchAiring(from, to, [token, this](int page) {
      PostToUi([page, token, this]() { if (token == load_token_) SetTask(L"schedule", L"Schedule: loading page {} from AniList"_format(page)); });
    }, &error);
    if (result) {
      Json json = Json::object();
      json["v"] = 2;
      json["week"] = static_cast<long long>(week);
      json["fetched"] = static_cast<long long>(std::time(nullptr));
      json["entries"] = Json::array();
      for (const auto& a : *result) {
        Json e = Json::object();
        e["id"] = a.media_id;
        e["ep"] = a.episode;
        e["at"] = a.airing_at;
        e["fmt"] = a.format;
        e["cc"] = a.country;
        e["cover"] = a.cover_url;
        e["romaji"] = WstrToStr(a.title_romaji);
        e["english"] = WstrToStr(a.title_english);
        json["entries"].push_back(e);
      }
      SaveToFile(json.dump(0), cache_file);
    }
    PostToUi([this, token, result = std::move(result), error]() mutable {
      if (token != load_token_) return;
      loading_ = false;
      EndTask(L"schedule");
      if (!result) {
        SetDlgItemText(IDC_STATIC_SCHEDULE_STATUS, (L"Could not load the schedule: " + error).c_str());
        return;
      }
      all_ = std::move(*result);
      SetDlgItemText(IDC_STATIC_SCHEDULE_STATUS, L"");
      Rebuild();
    });
  }, [this, token](const std::string& what) {
    PostToUi([this, token, what]() {
      if (token != load_token_) return;
      loading_ = false;
      EndTask(L"schedule");
      const auto message = L"Could not load the schedule: " + StrToWstr(what);
      SetDlgItemText(IDC_STATIC_SCHEDULE_STATUS, message.c_str());
      ui::ChangeStatusText(message);
      if (view_) ::InvalidateRect(view_, nullptr, FALSE);
    });
  }).detach();
}

bool ScheduleDialog::Visible(const organize::Airing& airing) const {
  const auto item = anime::db.Find(airing.media_id);
  const auto status = item ? item->GetMyStatus() : anime::MyStatus::NotInList;
  const auto checked = [this](int id) { return ::IsDlgButtonChecked(GetWindowHandle(), id) != 0; };
  switch (status) {
    case anime::MyStatus::Watching: if (!checked(IDC_CHECK_SCHEDULE_WATCHING)) return false; break;
    case anime::MyStatus::PlanToWatch: if (!checked(IDC_CHECK_SCHEDULE_PLANNING)) return false; break;
    case anime::MyStatus::NotInList: if (!checked(IDC_CHECK_SCHEDULE_NOTLIST)) return false; break;
    default: if (!checked(IDC_CHECK_SCHEDULE_OTHER)) return false; break;
  }
  if (item && checked(IDC_CHECK_SCHEDULE_HIDEHAVE) && item->IsEpisodeAvailable(airing.episode)) return false;

  // Format
  const auto& f = airing.format;
  const int format_id = f == "TV" ? IDC_CHECK_SCHEDULE_TV : f == "MOVIE" ? IDC_CHECK_SCHEDULE_MOVIE
                      : f == "TV_SHORT" ? IDC_CHECK_SCHEDULE_SHORT : IDC_CHECK_SCHEDULE_ONA;
  if (!checked(format_id)) return false;

  // Country of origin
  const auto& c = airing.country;
  const int country_id = c == "JP" || c.empty() ? IDC_CHECK_SCHEDULE_JP : c == "CN" ? IDC_CHECK_SCHEDULE_CN
                       : c == "KR" ? IDC_CHECK_SCHEDULE_KR : IDC_CHECK_SCHEDULE_OTHERCC;
  if (!checked(country_id)) return false;

  if (checked(IDC_CHECK_SCHEDULE_PREMIERE) && airing.episode != 1) return false;
  if (checked(IDC_CHECK_SCHEDULE_HIDEAIRED) && airing.airing_at <= static_cast<long long>(std::time(nullptr))) return false;

  // Title search (romaji, English, or the title shown in the list)
  wchar_t buffer[256] = L"";
  ::GetWindowTextW(::GetDlgItem(GetWindowHandle(), IDC_EDIT_SCHEDULE_SEARCH), buffer, 256);
  std::wstring query = buffer;
  if (!query.empty()) {
    query = organize::ToLowerAscii(query);
    const auto has = [&query](const std::wstring& title) { return organize::ToLowerAscii(title).find(query) != std::wstring::npos; };
    if (!has(airing.title_romaji) && !has(airing.title_english) && !(item && has(anime::GetPreferredTitle(*item)))) return false;
  }
  return true;
}

// Filters the week. Only needed when the week or a toggle changes.
void ScheduleDialog::Rebuild() {
  cards_.clear();
  if (!view_) return;

  std::vector<const organize::Airing*> shown;
  for (const auto& a : all_)
    if (a.airing_at >= week_start_ && a.airing_at < week_end_ && Visible(a)) shown.push_back(&a);
  std::sort(shown.begin(), shown.end(), [](const auto* a, const auto* b) {
    return a->airing_at != b->airing_at ? a->airing_at < b->airing_at : a->media_id < b->media_id;
  });
  for (const auto* a : shown) cards_.push_back({a, RECT{}});

  Layout();
  DownloadCovers();
}

// Places the filtered cards in seven columns; run again when the view is resized.
void ScheduleDialog::Layout() {
  if (!view_) return;
  RECT client{};
  ::GetClientRect(view_, &client);
  const int margin = ScaleX(6), header = ScaleY(30), card_h = ScaleY(66), gap = ScaleY(6);
  column_width_ = std::max<int>(ScaleX(170), (client.right - margin) / 7);  // narrower cards overlap their labels

  int bottoms[7] = {header, header, header, header, header, header, header};
  for (auto& card : cards_) {
    std::tm tm{};
    const std::time_t at = static_cast<std::time_t>(card.airing->airing_at);
    localtime_s(&tm, &at);
    const int day = (tm.tm_wday + 6) % 7;
    card.rect = RECT{margin / 2 + day * column_width_, bottoms[day], margin / 2 + (day + 1) * column_width_ - margin, bottoms[day] + card_h};
    bottoms[day] += card_h + gap;
  }
  content_height_ = *std::max_element(bottoms, bottoms + 7) + margin;
  UpdateScrollbar();
  ::InvalidateRect(view_, nullptr, TRUE);
}

// Clamps both scroll positions; a bar shows only when the content does not fit.
void ScheduleDialog::UpdateScrollbar() {
  const auto update = [this](int bar, int content, int& position) {
    RECT client{};
    ::GetClientRect(view_, &client);
    const int page = bar == SB_VERT ? client.bottom : client.right;
    position = std::clamp<int>(position, 0, std::max<int>(0, content - page));
    SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS};
    si.nMin = 0;
    si.nMax = std::max<int>(0, content - 1);
    si.nPage = page;
    si.nPos = position;
    ::SetScrollInfo(view_, bar, &si, TRUE);
  };
  update(SB_HORZ, 7 * column_width_, scroll_x_);
  update(SB_VERT, content_height_, scroll_);
}

base::Image* ScheduleDialog::CoverFor(int media_id) {
  if (anime::db.Find(media_id))
    if (const auto image = ui::image_db.GetImage(media_id)) return image;
  auto it = covers_.find(media_id);
  if (it == covers_.end()) {
    if (!cover_have_.count(media_id)) return nullptr;  // not on disk (as far as the worker has seen)
    auto image = std::make_unique<base::Image>();
    if (!image->Load((CoverDir() / (std::to_wstring(media_id) + L".jpg")).wstring())) image.reset();
    it = covers_.emplace(media_id, std::move(image)).first;
  }
  return it->second.get();
}

// Looks for the covers of shown cards on a worker and fetches the missing ones.
// Shows from the user's list use Taiga's own poster when it was downloaded;
// everything else is saved under data\schedule\covers.
void ScheduleDialog::DownloadCovers() {
  if (covers_busy_) return;
  struct Cover { int id; std::string url; std::wstring poster; };
  std::vector<Cover> todo;
  for (const auto& card : cards_) {
    const auto& a = *card.airing;
    if (a.cover_url.empty() || cover_checked_.count(a.media_id)) continue;
    if (std::any_of(todo.begin(), todo.end(), [&a](const auto& t) { return t.id == a.media_id; })) continue;
    todo.push_back({a.media_id, a.cover_url, anime::db.Find(a.media_id) ? anime::GetImagePath(a.media_id) : L""});
  }
  if (todo.empty()) return;
  covers_busy_ = true;
  base::GuardedThread([this, todo]() {
    std::error_code ec;
    fs::create_directories(CoverDir(), ec);
    for (const auto& cover : todo) {
      bool have = false;
      if (cover.poster.empty() || !fs::exists(cover.poster, ec)) {
        const auto file = CoverDir() / (std::to_wstring(cover.id) + L".jpg");
        have = fs::exists(file, ec);
        if (!have && IsAniListUrl(cover.url)) {
          have = ::URLDownloadToFileW(nullptr, StrToWstr(cover.url).c_str(), file.c_str(), 0, nullptr) == S_OK;
          if (!have) fs::remove(file, ec);
        }
      }
      PostToUi([this, id = cover.id, have]() {
        cover_checked_.insert(id);  // not asked again this session
        if (!have) return;
        cover_have_.insert(id);
        covers_.erase(id);
        ::InvalidateRect(view_, nullptr, FALSE);
      });
    }
    PostToUi([this]() {
      covers_busy_ = false;
      DownloadCovers();  // cards that appeared while this ran
    });
  }, [this](const std::string& what) {
    PostToUi([this, what]() {
      covers_busy_ = false;
      ui::ChangeStatusText(L"Schedule covers: " + StrToWstr(what));
    });
  }).detach();
}

void ScheduleDialog::Paint(HDC hdc, const RECT& client) {
  const bool dark = ui::dark::Enabled();
  const COLORREF back = dark ? RGB(32, 32, 32) : RGB(255, 255, 255), card_back = dark ? RGB(43, 43, 43) : RGB(244, 245, 247),
                 card_edge = dark ? RGB(66, 66, 66) : RGB(222, 224, 228);
  const COLORREF ink = dark ? RGB(228, 228, 228) : RGB(30, 30, 30);
  const HBRUSH back_brush = ::CreateSolidBrush(back);
  ::FillRect(hdc, &client, back_brush);
  ::DeleteObject(back_brush);
  ::SetBkMode(hdc, TRANSPARENT);

  const std::time_t now = std::time(nullptr);
  const int margin = ScaleX(6);
  std::tm today{};
  localtime_s(&today, &now);

  // Day headers
  ::SelectObject(hdc, bold_);
  for (int day = 0; day < 7; ++day) {
    const std::time_t t = week_start_ + static_cast<std::time_t>(day) * 86400 + 12 * 3600;
    std::tm tm{};
    localtime_s(&tm, &t);
    const bool is_today = week_offset_ == 0 && tm.tm_yday == today.tm_yday && tm.tm_year == today.tm_year;
    RECT r{margin / 2 + day * column_width_ + ScaleX(4) - scroll_x_, -scroll_ + ScaleY(4), margin / 2 + (day + 1) * column_width_ - margin - scroll_x_, -scroll_ + ScaleY(26)};
    ::SetTextColor(hdc, is_today ? RGB(30, 110, 220) : ink);
    const auto text = FormatTime(t, L"%a %d %b");
    ::DrawTextW(hdc, text.c_str(), -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
  }

  const int pad = ScaleX(5);
  for (const auto& card : cards_) {
    RECT r = card.rect;
    ::OffsetRect(&r, -scroll_x_, -scroll_);
    if (r.bottom < 0 || r.top > client.bottom || r.right < 0 || r.left > client.right) continue;
    const auto& a = *card.airing;
    const auto item = anime::db.Find(a.media_id);
    const auto status = item ? item->GetMyStatus() : anime::MyStatus::NotInList;
    const bool aired = a.airing_at <= now;

    HBRUSH fill = ::CreateSolidBrush(card_back);
    HPEN pen = ::CreatePen(PS_SOLID, 1, card_edge);
    const auto old_pen = ::SelectObject(hdc, pen);
    const auto old_brush = ::SelectObject(hdc, fill);
    ::RoundRect(hdc, r.left, r.top, r.right, r.bottom, ScaleX(6), ScaleX(6));
    ::SelectObject(hdc, old_pen);
    ::SelectObject(hdc, old_brush);
    ::DeleteObject(pen);
    ::DeleteObject(fill);

    // List status stripe
    const COLORREF stripe = StatusColor(status);
    if (stripe != CLR_INVALID) {
      const HBRUSH b = ::CreateSolidBrush(stripe);
      RECT s{r.left + 1, r.top + ScaleY(6), r.left + ScaleX(4), r.bottom - ScaleY(6)};
      ::FillRect(hdc, &s, b);
      ::DeleteObject(b);
    }

    // Cover
    const int cover_w = ScaleX(40), cover_h = r.bottom - r.top - 2 * ScaleY(5);
    RECT cr{r.left + ScaleX(7), r.top + ScaleY(5), r.left + ScaleX(7) + cover_w, r.top + ScaleY(5) + cover_h};
    if (const auto image = CoverFor(a.media_id)) {
      ::SetStretchBltMode(hdc, HALFTONE);
      ::StretchBlt(hdc, cr.left, cr.top, cover_w, cover_h, image->dc.Get(), 0, 0, image->rect.Width(), image->rect.Height(), SRCCOPY);
    } else {
      const HBRUSH b = ::CreateSolidBrush(dark ? RGB(58, 58, 58) : RGB(226, 228, 232));
      ::FillRect(hdc, &cr, b);
      ::DeleteObject(b);
    }

    const COLORREF dim = RGB(130, 130, 135), normal = ink;
    const int tx = cr.right + pad;

    // Time and countdown
    ::SelectObject(hdc, bold_);
    ::SetTextColor(hdc, aired ? dim : normal);
    RECT tr{tx, r.top + ScaleY(4), r.right - pad, r.top + ScaleY(20)};
    const auto time_text = FormatTime(static_cast<std::time_t>(a.airing_at), L"%H:%M");
    ::DrawTextW(hdc, time_text.c_str(), -1, &tr, DT_LEFT | DT_SINGLELINE | DT_NOPREFIX);
    ::SelectObject(hdc, small_);
    ::SetTextColor(hdc, dim);
    const auto count = Countdown(static_cast<std::time_t>(a.airing_at), now);
    ::DrawTextW(hdc, count.c_str(), -1, &tr, DT_RIGHT | DT_SINGLELINE | DT_NOPREFIX);

    // Title (two lines)
    std::wstring title = item ? anime::GetPreferredTitle(*item) : (!a.title_romaji.empty() ? a.title_romaji : a.title_english);
    ::SelectObject(hdc, font_);
    ::SetTextColor(hdc, aired ? dim : normal);
    RECT ttr{tx, r.top + ScaleY(20), r.right - pad, r.bottom - ScaleY(16)};
    ::DrawTextW(hdc, title.c_str(), -1, &ttr, DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX | DT_EDITCONTROL);

    // Episode, format, and a check when the file is on disk
    ::SelectObject(hdc, small_);
    ::SetTextColor(hdc, dim);
    const bool have = item && item->IsEpisodeAvailable(a.episode);
    std::wstring line = L"EP" + std::to_wstring(a.episode);
    if (!a.format.empty()) line += L" · " + StrToWstr(a.format == "MOVIE" ? "Movie" : a.format);
    RECT lr{tx, r.bottom - ScaleY(16), r.right - pad - (have ? ScaleX(16) : 0), r.bottom - ScaleY(3)};
    ::DrawTextW(hdc, line.c_str(), -1, &lr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    if (have) {
      ::SelectObject(hdc, symbol_);
      ::SetTextColor(hdc, RGB(60, 170, 80));
      RECT kr{r.right - pad - ScaleX(16), r.bottom - ScaleY(18), r.right - pad, r.bottom - ScaleY(2)};
      ::DrawTextW(hdc, L"\u2713", -1, &kr, DT_RIGHT | DT_SINGLELINE | DT_NOPREFIX);
    }
  }

  if (cards_.empty()) {
    ::SelectObject(hdc, font_);
    ::SetTextColor(hdc, RGB(120, 120, 120));
    RECT r{margin, ScaleY(50), client.right - margin, ScaleY(90)};
    const wchar_t* text = loading_ ? L"Loading..." : L"Nothing airs this week with the current toggles.";
    ::DrawTextW(hdc, text, -1, &r, DT_LEFT | DT_NOPREFIX);
  }
}

void ScheduleDialog::ScrollTo(int x, int y) {
  scroll_x_ = x;
  scroll_ = y;
  UpdateScrollbar();  // clamps
  ::InvalidateRect(view_, nullptr, FALSE);
}

void ScheduleDialog::OpenAnime(int media_id) {
  if (anime::db.Find(media_id)) {
    DlgAnimePage.Open(media_id);
    return;
  }
  FetchThen(media_id, false);  // not known locally (not on the list)
}

void ScheduleDialog::FetchThen(int media_id, bool menu) {
  pending_open_ = media_id;
  pending_menu_ = menu;
  pending_tries_ = 0;
  ui::ChangeStatusText(L"Loading anime information...");
  sync::GetMetadataById(media_id);
  ::SetTimer(view_, kOpenTimer, 300, nullptr);
}

void ScheduleDialog::ShowMenu(int media_id, POINT screen) {
  const auto item = anime::db.Find(media_id);
  if (!item) {
    pending_point_ = screen;
    FetchThen(media_id, true);
    return;
  }
  std::vector<int> ids{media_id};
  if (item->IsInList()) {  // the same menu as the Anime List
    DlgAnimeList.SelectAnimeId(media_id);
    ui::Menus.UpdateAll(item);
    const auto command = ui::Menus.Show(DlgMain.GetWindowHandle(), screen.x, screen.y, L"RightClick");
    LPARAM parameter = media_id;
    if (command == L"EditDelete()" || command.rfind(L"ToggleCustomList(", 0) == 0 || command == L"NewCustomList()")
      parameter = reinterpret_cast<LPARAM>(&ids);
    if (!command.empty()) ExecuteCommand(command, 0, parameter);
  } else {  // the same menu as Seasons: add to list, web page, trailer
    ui::Menus.UpdateSeasonList(false, !item->GetTrailerId().empty());
    const auto command = ui::Menus.Show(DlgMain.GetWindowHandle(), screen.x, screen.y, L"SeasonList");
    const bool multi = command.rfind(L"AddToList", 0) == 0 || command.rfind(L"Season_RefreshItemData", 0) == 0 ||
                       command.rfind(L"ViewAnimePage", 0) == 0 || command.rfind(L"WatchTrailer", 0) == 0;
    if (!command.empty()) ExecuteCommand(command, TRUE, multi ? reinterpret_cast<LPARAM>(&ids) : media_id);
  }
  Rebuild();  // the list status filters may now place this card differently
  ::InvalidateRect(view_, nullptr, FALSE);
}

LRESULT ScheduleDialog::ViewProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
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
      if (wparam == kClockTimer) ::InvalidateRect(hwnd, nullptr, FALSE);
      if (wparam == kOpenTimer) {  // waiting for the details of a show that is not on the list
        if (anime::db.Find(pending_open_)) {
          ::KillTimer(hwnd, kOpenTimer);
          const int id = pending_open_;
          pending_open_ = 0;
          if (pending_menu_) ShowMenu(id, pending_point_);
          else DlgAnimePage.Open(id);
        } else if (++pending_tries_ > 50) {
          ::KillTimer(hwnd, kOpenTimer);
          pending_open_ = 0;
          ui::ChangeStatusText(L"Could not load that anime from AniList.");
        }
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
        case SB_TOP: pos = 0; break;
        case SB_BOTTOM: pos = si.nMax; break;
      }
      ScrollTo(scroll_x_, pos);
      return 0;
    }
    case WM_HSCROLL: {
      SCROLLINFO si{sizeof(si), SIF_ALL};
      ::GetScrollInfo(hwnd, SB_HORZ, &si);
      int pos = si.nPos;
      switch (LOWORD(wparam)) {
        case SB_LINELEFT: pos -= ScaleX(30); break;
        case SB_LINERIGHT: pos += ScaleX(30); break;
        case SB_PAGELEFT: pos -= si.nPage; break;
        case SB_PAGERIGHT: pos += si.nPage; break;
        case SB_THUMBTRACK: pos = si.nTrackPos; break;
        case SB_LEFT: pos = 0; break;
        case SB_RIGHT: pos = si.nMax; break;
      }
      ScrollTo(pos, scroll_);
      return 0;
    }
    case WM_MOUSEWHEEL: {
      const int delta = GET_WHEEL_DELTA_WPARAM(wparam) * ScaleY(60) / WHEEL_DELTA;
      if (GET_KEYSTATE_WPARAM(wparam) & MK_SHIFT)
        ScrollTo(scroll_x_ - delta, scroll_);
      else
        ScrollTo(scroll_x_, scroll_ - delta);
      return 0;
    }
    case WM_MOUSEHWHEEL:
      ScrollTo(scroll_x_ + GET_WHEEL_DELTA_WPARAM(wparam) * ScaleX(60) / WHEEL_DELTA, scroll_);
      return 0;
    case WM_GETDLGCODE:
      return DLGC_WANTARROWS;
    case WM_KEYDOWN: {
      RECT client{};
      ::GetClientRect(hwnd, &client);
      switch (wparam) {
        case VK_UP: ScrollTo(scroll_x_, scroll_ - ScaleY(30)); break;
        case VK_DOWN: ScrollTo(scroll_x_, scroll_ + ScaleY(30)); break;
        case VK_LEFT: ScrollTo(scroll_x_ - ScaleX(30), scroll_); break;
        case VK_RIGHT: ScrollTo(scroll_x_ + ScaleX(30), scroll_); break;
        case VK_PRIOR: ScrollTo(scroll_x_, scroll_ - client.bottom); break;
        case VK_NEXT: ScrollTo(scroll_x_, scroll_ + client.bottom); break;
        case VK_HOME: ScrollTo(scroll_x_, 0); break;
        case VK_END: ScrollTo(scroll_x_, content_height_); break;
      }
      return 0;
    }
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONDOWN:
      ::SetFocus(hwnd);
      {
        const POINT pt{GET_X_LPARAM(lparam) + scroll_x_, GET_Y_LPARAM(lparam) + scroll_};
        for (const auto& card : cards_)
          if (::PtInRect(&card.rect, pt)) {
            OpenAnime(card.airing->media_id);
            break;
          }
      }
      return 0;
    case WM_RBUTTONUP: {
      const POINT pt{GET_X_LPARAM(lparam) + scroll_x_, GET_Y_LPARAM(lparam) + scroll_};
      for (const auto& card : cards_)
        if (::PtInRect(&card.rect, pt)) {
          const int id = card.airing->media_id;  // the menu can rebuild the cards
          POINT screen;
          ::GetCursorPos(&screen);
          ShowMenu(id, screen);
          break;
        }
      return 0;
    }
    case WM_SETCURSOR: {
      POINT pt;
      ::GetCursorPos(&pt);
      ::ScreenToClient(hwnd, &pt);
      pt.x += scroll_x_;
      pt.y += scroll_;
      for (const auto& card : cards_)
        if (::PtInRect(&card.rect, pt)) {
          ::SetCursor(::LoadCursor(nullptr, IDC_HAND));
          return TRUE;
        }
      break;
    }
  }
  return ::DefWindowProcW(hwnd, message, wparam, lparam);
}

}  // namespace ui
