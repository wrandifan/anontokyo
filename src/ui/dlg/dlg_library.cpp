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
#include "ui/dlg/dlg_library.h"

#include <windows.h>
#include <uxtheme.h>
#include <windowsx.h>
#include <shellapi.h>
#include <winnetwk.h>

#include <algorithm>
#include <ctime>
#include <mutex>
#include <optional>
#include <thread>

#include "base/format.h"
#include "base/guarded_thread.h"
#include "base/gfx.h"
#include "base/string.h"
#include "media/anime_db.h"
#include "media/anime_item.h"
#include "media/anime_util.h"
#include "organize/local_files.h"
#include "organize/path_map.h"
#include "ui/dlg/dlg_main.h"
#include "taiga/resource.h"
#include "taiga/settings.h"
#include "ui/dialog.h"
#include "ui/dlg/dlg_anime_page.h"
#include "ui/dlg/dlg_main.h"
#include "ui/hato.h"
#include "ui/resource.h"
#include "ui/ui.h"

#pragma comment(lib, "mpr.lib")

namespace ui {

LibraryDialog DlgLibrary;

namespace {

namespace fs = std::filesystem;

constexpr wchar_t kViewClass[] = L"AnontokyoLibraryView";
constexpr UINT_PTR kCoverTimer = 1;

enum Command { kOpen = 1, kExplorer, kAnimePage, kSubs, kCopy, kRefresh };

// A mapped network drive (Z:) and its share path (\\server\share) are the same place.
organize::PathMap MapDrives() {
  organize::PathMap map;
  for (wchar_t letter = L'A'; letter <= L'Z'; ++letter) {
    const wchar_t drive[3] = {letter, L':', 0};
    if (::GetDriveTypeW((std::wstring(drive) + L"\\").c_str()) != DRIVE_REMOTE) continue;
    wchar_t remote[MAX_PATH];
    DWORD size = MAX_PATH;
    if (::WNetGetConnectionW(drive, remote, &size) == NO_ERROR) map.AddAlias(remote, drive);
  }
  return map;
}

// Asking Windows about network drives can block, so it is done on a worker and
// remembered. `refresh` asks again (workers only).
organize::PathMap DriveMap(bool refresh = false) {
  static std::mutex mutex;
  static std::optional<organize::PathMap> cached;
  if (!refresh) {
    std::lock_guard lock(mutex);
    if (cached) return *cached;
  }
  auto map = MapDrives();  // outside the lock: a slow refresh must not block readers
  std::lock_guard lock(mutex);
  cached = map;
  return map;
}

// UI thread only.
void ShowStopped(const std::string& what) {
  const auto message = L"Library: " + StrToWstr(what);
  ChangeStatusText(message);
}

bool HasExt(const std::wstring& name, std::initializer_list<const wchar_t*> exts) {
  const auto dot = name.find_last_of(L'.');
  if (dot == std::wstring::npos) return false;
  std::wstring ext = name.substr(dot + 1);
  std::transform(ext.begin(), ext.end(), ext.begin(), ::towlower);
  for (const auto* e : exts)
    if (ext == e) return true;
  return false;
}
bool IsVideo(const std::wstring& name) { return HasExt(name, {L"mkv", L"mp4", L"avi", L"webm", L"m4v", L"mov", L"ts", L"wmv"}); }
bool IsSubtitle(const std::wstring& name) { return HasExt(name, {L"srt", L"ass", L"ssa", L"vtt", L"sub"}); }

std::wstring FormatSize(unsigned long long bytes) {
  const wchar_t* units[] = {L"B", L"KB", L"MB", L"GB", L"TB"};
  double value = static_cast<double>(bytes);
  int unit = 0;
  while (value >= 1024 && unit < 4) { value /= 1024; ++unit; }
  return unit == 0 ? L"{} B"_format(bytes) : L"{:.1f} {}"_format(value, units[unit]);
}

std::wstring FormatDate(const FILETIME& ft) {
  FILETIME local;
  SYSTEMTIME st;
  if (!::FileTimeToLocalFileTime(&ft, &local) || !::FileTimeToSystemTime(&local, &st)) return L"";
  return L"{:04}-{:02}-{:02}"_format(st.wYear, st.wMonth, st.wDay);
}

std::wstring Label(const std::wstring& root) {
  fs::path p(root);
  auto name = p.filename().wstring();
  if (name.empty()) name = p.root_name().wstring();
  return name.empty() ? root : name;
}

void CopyText(HWND hwnd, const std::wstring& text) {
  if (!::OpenClipboard(hwnd)) return;
  ::EmptyClipboard();
  const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  if (HGLOBAL mem = ::GlobalAlloc(GMEM_MOVEABLE, bytes)) {
    memcpy(::GlobalLock(mem), text.c_str(), bytes);
    ::GlobalUnlock(mem);
    ::SetClipboardData(CF_UNICODETEXT, mem);
  }
  ::CloseClipboard();
}

}  // namespace

BOOL LibraryDialog::OnInitDialog() {
  static bool registered = false;
  if (!registered) {
    WNDCLASSW wc{};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = [](HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
      return DlgLibrary.ViewProc(hwnd, message, wparam, lparam);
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
  heading_ = make(13, FW_SEMIBOLD, L"Segoe UI");
  symbol_ = make(11, FW_NORMAL, L"Segoe UI Symbol");
  glyph_ = make(16, FW_NORMAL, L"Segoe MDL2 Assets");
  // have the drive list ready before anything needs it on this thread
  base::GuardedThread([]() { DriveMap(true); }, [](const std::string&) {}).detach();
  if (roots_.empty()) roots_ = taiga::settings.GetLibraryFolders();
  if (root_ < 0 && roots_.size() == 1) SetRoot(0);
  return TRUE;
}

INT_PTR LibraryDialog::DialogProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
  switch (uMsg) {
    case WM_MOUSEWHEEL:
      if (view_) return ::SendMessageW(view_, uMsg, wParam, lParam);
      break;
  }
  return DialogProcDefault(hwnd, uMsg, wParam, lParam);
}

void LibraryDialog::OnSize(UINT uMsg, UINT nType, SIZE size) {
  if (uMsg != WM_SIZE || !view_) return;
  ::SetWindowPos(view_, nullptr, 0, 0, size.cx, size.cy, SWP_NOZORDER);
}

fs::path LibraryDialog::RootPath() const {
  return root_ >= 0 && root_ < static_cast<int>(roots_.size()) ? fs::path(roots_[root_]) : fs::path();
}

fs::path LibraryDialog::PathOf(const Entry& entry) const { return path_ / entry.name; }

void LibraryDialog::SetRoot(int index) {
  roots_ = taiga::settings.GetLibraryFolders();
  history_.clear();
  scroll_ = 0;
  if (index < 0 || index >= static_cast<int>(roots_.size())) {
    root_ = -1;
    path_.clear();
    entries_.clear();
    token_++;
    loading_ = false;
    if (view_) ::InvalidateRect(view_, nullptr, TRUE);
    return;
  }
  root_ = index;
  NavigateTo(fs::path(roots_[index]), false);
}

void LibraryDialog::RestoreState(int root, const std::wstring& path) {
  if (root != root_) SetRoot(root);
  if (root >= 0 && !path.empty() && fs::path(path) != path_) NavigateTo(fs::path(path), false);
}

bool LibraryDialog::OpenPath(const std::wstring& path) {
  roots_ = taiga::settings.GetLibraryFolders();
  const auto map = DriveMap();
  const std::wstring key = map.Key(path);
  for (size_t i = 0; i < roots_.size(); ++i) {
    const std::wstring root_key = map.Key(roots_[i]);
    if (key == root_key || key.rfind(root_key + L"\\", 0) == 0) {
      {
        MainDialog::Navigation::Pause pause;  // SetRoot and NavigateTo are one step
        SetRoot(static_cast<int>(i));
        // keep the folder as the user's own spelling when it is inside the root's spelling
        const fs::path canonical_root = map.Canonical(roots_[i]);
        const auto rel = map.Canonical(path).lexically_relative(canonical_root);
        NavigateTo(rel.empty() || rel == L"." ? fs::path(roots_[i]) : fs::path(roots_[i]) / rel, false);
      }
      DlgMain.navigation.Record();
      return true;
    }
  }
  return false;
}

void LibraryDialog::NavigateTo(const fs::path& path, bool remember) {
  if (remember && !path_.empty()) history_.push_back(path_);
  path_ = path;
  scroll_ = 0;
  Reload();
  if (remember) DlgMain.navigation.Record();
}

// Lists the folder on a worker thread (the share can be slow) and swaps the result in.
void LibraryDialog::Reload() {
  entries_.clear();
  details_.clear();
  details_loading_ = false;
  loading_ = true;
  failed_ = false;
  const int token = ++token_;
  if (view_) ::InvalidateRect(view_, nullptr, TRUE);
  const fs::path dir = path_;
  base::GuardedThread([this, dir, token]() {
    DriveMap(true);
    std::vector<Entry> list;
    bool failed = false;
    WIN32_FIND_DATAW data;
    const HANDLE find = ::FindFirstFileExW((dir / L"*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
                                           FIND_FIRST_EX_LARGE_FETCH);
    if (find == INVALID_HANDLE_VALUE) {
      failed = ::GetLastError() != ERROR_FILE_NOT_FOUND;
    } else {
      do {
        const std::wstring name = data.cFileName;
        if (name == L"." || name == L"..") continue;
        if (data.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
        Entry e;
        e.name = name;
        e.is_dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        e.size = (static_cast<unsigned long long>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        e.modified = data.ftLastWriteTime;
        list.push_back(std::move(e));
      } while (::FindNextFileW(find, &data));
      ::FindClose(find);
    }
    std::sort(list.begin(), list.end(), [](const Entry& a, const Entry& b) {
      if (a.is_dir != b.is_dir) return a.is_dir;
      return ::CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
    PostToUi([this, token, failed, list = std::move(list)]() mutable {
      if (token != token_) return;  // the user already went somewhere else
      // folders linked to an anime of the list
      const auto map = DriveMap();
      std::map<std::wstring, int> linked;
      for (auto& [id, item] : anime::db.items) {
        const auto folder = item.GetFolder();
        if (!folder.empty()) linked[map.Key(folder)] = id;
      }
      for (auto& e : list)
        if (e.is_dir) {
          const auto it = linked.find(map.Key(path_ / e.name));
          if (it != linked.end()) e.anime_id = it->second;
        }
      entries_ = std::move(list);
      loading_ = false;
      failed_ = failed;
      // Subtitle files named after a video next to them are shown with that video
      std::vector<std::wstring> stems;
      std::vector<std::wstring> videos;
      for (const auto& e : entries_)
        if (!e.is_dir && IsVideo(e.name)) {
          stems.push_back(e.name.substr(0, e.name.find_last_of(L'.')) + L".");
          videos.push_back((path_ / e.name).wstring());
        }
      for (auto& e : entries_)
        if (!e.is_dir && IsSubtitle(e.name))
          for (const auto& stem : stems)
            if (e.name.size() > stem.size() && _wcsnicmp(e.name.c_str(), stem.c_str(), stem.size()) == 0) { e.attached_sub = true; break; }
      if (!videos.empty() && videos.size() <= 300) {  // group, resolution, codecs and subtitles of each episode (like the Local tab)
        details_loading_ = true;
        base::GuardedThread([this, token, videos]() {
          std::map<std::wstring, organize::LocalFile> found;
          for (const auto& v : videos) {
            found[fs::path(v).filename().wstring()] = organize::DescribeLocalFile(v);
          }
          PostToUi([this, token, found = std::move(found)]() mutable {
            if (token != token_) return;
            details_ = std::move(found);
            details_loading_ = false;
            if (view_) ::InvalidateRect(view_, nullptr, FALSE);
          });
        }, [this, token](const std::string& what) {
          PostToUi([this, token, what]() {
            if (token != token_) return;
            details_loading_ = false;
            ShowStopped(what);
            if (view_) ::InvalidateRect(view_, nullptr, FALSE);
          });
        }).detach();
      }
      if (view_) ::InvalidateRect(view_, nullptr, FALSE);
    });
  }, [this, token](const std::string& what) {
    PostToUi([this, token, what]() {
      if (token != token_) return;
      loading_ = false;
      failed_ = true;
      ShowStopped(what);
      if (view_) ::InvalidateRect(view_, nullptr, FALSE);
    });
  }).detach();
}

void LibraryDialog::UpdateScrollbar(int client_height) {
  SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS};
  si.nMin = 0;
  si.nMax = std::max<int>(0, content_height_ - 1);
  si.nPage = client_height;
  scroll_ = std::clamp<int>(scroll_, 0, std::max<int>(0, content_height_ - client_height));
  si.nPos = scroll_;
  ::SetScrollInfo(view_, SB_VERT, &si, TRUE);
}

// Clamped before the next paint, so nothing is ever drawn past either end
void LibraryDialog::ScrollTo(int position) {
  RECT client{};
  ::GetClientRect(view_, &client);
  scroll_ = std::clamp<int>(position, 0, std::max<int>(0, content_height_ - client.bottom));
  ::InvalidateRect(view_, nullptr, FALSE);
}

void LibraryDialog::Paint(HDC hdc, const RECT& client) {
  hits_.clear();
  const bool dark = ui::dark::Enabled();
  const COLORREF back = dark ? RGB(32, 32, 32) : RGB(255, 255, 255);
  const COLORREF ink = dark ? RGB(236, 236, 236) : RGB(30, 30, 30);
  const COLORREF dim = dark ? RGB(160, 160, 165) : RGB(110, 110, 115);
  const COLORREF accent = ui::dark::Accent();
  const COLORREF panel = dark ? RGB(43, 43, 45) : RGB(240, 241, 244);
  const COLORREF chip = dark ? RGB(58, 58, 60) : RGB(228, 229, 233);
  {
    const HBRUSH b = ::CreateSolidBrush(back);
    ::FillRect(hdc, &client, b);
    ::DeleteObject(b);
  }
  ::SetBkMode(hdc, TRANSPARENT);
  const int margin = ScaleX(28);
  const int width = client.right;
  const auto S = [&](const RECT& r) { RECT o = r; ::OffsetRect(&o, 0, -scroll_); return o; };
  const auto fill_round = [&](const RECT& r, COLORREF color, int radius) {
    const HBRUSH b = ::CreateSolidBrush(color);
    const HGDIOBJ ob = ::SelectObject(hdc, b);
    const HGDIOBJ op = ::SelectObject(hdc, ::GetStockObject(NULL_PEN));
    ::RoundRect(hdc, r.left, r.top, r.right + 1, r.bottom + 1, radius, radius);
    ::SelectObject(hdc, op);
    ::SelectObject(hdc, ob);
    ::DeleteObject(b);
  };
  const auto text_at = [&](const std::wstring& text, RECT r, HFONT font, COLORREF color, UINT flags) {
    ::SelectObject(hdc, font);
    ::SetTextColor(hdc, color);
    ::DrawTextW(hdc, text.c_str(), -1, &r, flags | DT_NOPREFIX);
  };

  // Toolbar: back, up, breadcrumb
  int x = margin;
  const int bar_top = ScaleY(14), bar_h = ScaleY(32);
  const auto pill = [&](Hit::Kind kind, int value, const std::wstring& label, HFONT font, COLORREF color, bool bg, bool clickable) {
    SIZE sz{};
    ::SelectObject(hdc, font);
    ::GetTextExtentPoint32W(hdc, label.c_str(), static_cast<int>(label.size()), &sz);
    RECT r{x, bar_top, x + sz.cx + ScaleX(bg ? 24 : 10), bar_top + bar_h};
    if (clickable) hits_.push_back({kind, r, value});
    const RECT s = S(r);
    if (bg) fill_round(s, chip, ScaleX(16));
    text_at(label, s, font, color, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    x = r.right + ScaleX(bg ? 8 : 0);
  };
  const bool in_dir = root_ >= 0;
  if (in_dir) {
    pill(Hit::Back, 0, L"\u2039", symbol_, DlgMain.navigation.CanGoBack() ? ink : dim, true, DlgMain.navigation.CanGoBack());
    pill(Hit::Up, 0, L"\u2191", symbol_, path_ == RootPath() ? dim : ink, true, path_ != RootPath());
    x += ScaleX(8);
    // breadcrumb: root label, then each component below it
    const fs::path root = RootPath();
    std::vector<fs::path> parts;
    std::vector<std::wstring> names;
    parts.push_back(root);
    names.push_back(Label(roots_[root_]));
    std::error_code ec;
    const auto rel = path_.lexically_relative(root);
    fs::path acc = root;
    if (!rel.empty() && *rel.begin() != L"..")
      for (const auto& part : rel) {
        if (part == L"." || part.empty()) continue;
        acc /= part;
        parts.push_back(acc);
        names.push_back(part.wstring());
      }
    for (size_t i = 0; i < names.size(); ++i) {
      if (i) {
        RECT sep{x, bar_top, x + ScaleX(14), bar_top + bar_h};
        text_at(L"\u203A", S(sep), symbol_, dim, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        x += ScaleX(14);
      }
      const bool last = i + 1 == names.size();
      pill(Hit::Crumb, static_cast<int>(i), names[i], last ? bold_ : font_, last ? ink : dim, false, !last);
      if (x > width - ScaleX(200)) break;
      // keep the paths for hit handling
    }
    // remember the breadcrumb targets for clicks (value = depth below the root)
  } else {
    RECT r{x, bar_top, width - margin, bar_top + bar_h};
    text_at(L"Library folders", S(r), heading_, ink, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  }
  int seasons_left = width - margin;
  {  // the other half of this page: the seasons browser (the Seasons page has the switch back)
    const std::wstring label = L"Seasons";
    SIZE sz{};
    ::SelectObject(hdc, font_);
    ::GetTextExtentPoint32W(hdc, label.c_str(), static_cast<int>(label.size()), &sz);
    RECT r{width - margin - (sz.cx + ScaleX(28)), bar_top, width - margin, bar_top + bar_h};
    seasons_left = r.left;
    hits_.push_back({Hit::Seasons, r, 0});
    const RECT s = S(r);
    fill_round(s, chip, ScaleX(16));
    text_at(label, s, font_, ink, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  }
  int y = bar_top + bar_h + ScaleY(18);

  missing_cover_ = false;
  if (!in_dir) {
    // Overview: one tile per library folder
    const int tw = ScaleX(300), th = ScaleY(84), gap = ScaleX(16);
    const int per_row = std::max(1, (width - 2 * margin + gap) / (tw + gap));
    if (roots_.empty()) {
      RECT r{margin, y, width - margin, y + ScaleY(24)};
      text_at(L"No library folders yet. Add one in Settings > Library > Folders.", S(r), font_, dim, DT_LEFT | DT_SINGLELINE);
      y += ScaleY(30);
    }
    for (size_t i = 0; i < roots_.size(); ++i) {
      const int col = static_cast<int>(i) % per_row, row = static_cast<int>(i) / per_row;
      RECT r{margin + col * (tw + gap), y + row * (th + gap), margin + col * (tw + gap) + tw, y + row * (th + gap) + th};
      hits_.push_back({Hit::Root, r, static_cast<int>(i)});
      const RECT s = S(r);
      fill_round(s, panel, ScaleX(14));
      text_at(L"\uE838", RECT{s.left + ScaleX(14), s.top, s.left + ScaleX(58), s.bottom}, glyph_, accent, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      text_at(Label(roots_[i]), RECT{s.left + ScaleX(66), s.top + ScaleY(16), s.right - ScaleX(10), s.top + ScaleY(38)}, bold_, ink, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
      text_at(roots_[i], RECT{s.left + ScaleX(66), s.top + ScaleY(40), s.right - ScaleX(10), s.top + ScaleY(62)}, small_, dim, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_PATH_ELLIPSIS);
    }
    y += static_cast<int>((roots_.size() + per_row - 1) / per_row) * (th + gap);
    content_height_ = y + ScaleY(20);
    UpdateScrollbar(client.bottom);
    return;
  }

  // Summary line
  {
    int dirs = 0, files = 0;
    unsigned long long total = 0;
    for (const auto& e : entries_) {
      if (e.is_dir) ++dirs; else { ++files; total += e.size; }
    }
    std::wstring summary = loading_ ? L"Loading..." : failed_ ? L"Could not read this folder." : L"{} folders · {} files · {}"_format(dirs, files, FormatSize(total));
    if (details_loading_) summary += L"  ·  reading file details...";
    const int right = seasons_left - ScaleX(12);
    RECT r{std::max<int>(right - ScaleX(360), x + ScaleX(8)), bar_top, right, bar_top + bar_h};  // x = end of the breadcrumb
    if (r.right > r.left)
      text_at(summary, S(r), small_, dim, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
  }

  const auto section = [&](const std::wstring& title) {
    RECT r{margin, y, width - margin, y + ScaleY(30)};
    text_at(title, S(r), heading_, ink, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    y += ScaleY(36);
  };

  // Shows: folders linked to an anime, as covers
  const int card_w = ScaleX(124), cover_h = ScaleY(176), gap = ScaleX(14), card_h = cover_h + ScaleY(58);
  {
    std::vector<int> shows;
    for (size_t i = 0; i < entries_.size(); ++i)
      if (entries_[i].is_dir && entries_[i].anime_id > 0) shows.push_back(static_cast<int>(i));
    if (!shows.empty()) {
      section(L"Shows");
      const int per_row = std::max(1, (width - 2 * margin + gap) / (card_w + gap));
      for (size_t k = 0; k < shows.size(); ++k) {
        const int col = static_cast<int>(k) % per_row, row = static_cast<int>(k) / per_row;
        const auto& e = entries_[shows[k]];
        RECT r{margin + col * (card_w + gap), y + row * (card_h + gap), margin + col * (card_w + gap) + card_w,
               y + row * (card_h + gap) + card_h};
        hits_.push_back({Hit::Folder, r, shows[k]});
        const RECT s = S(r);
        if (s.bottom < 0 || s.top > client.bottom) continue;
        RECT cover{s.left, s.top, s.left + card_w, s.top + cover_h};
        if (const auto image = ui::image_db.GetImage(e.anime_id)) {
          ::SetStretchBltMode(hdc, HALFTONE);
          ::SetBrushOrgEx(hdc, 0, 0, nullptr);
          ::StretchBlt(hdc, cover.left, cover.top, card_w, cover_h, image->dc.Get(), 0, 0, image->rect.Width(),
                       image->rect.Height(), SRCCOPY);
        } else {
          fill_round(cover, panel, 0);
          ui::image_db.Load(e.anime_id, true);
          missing_cover_ = true;
        }
        const auto item = anime::db.Find(e.anime_id);
        const std::wstring title = item ? anime::GetPreferredTitle(*item) : e.name;
        text_at(title, RECT{s.left, cover.bottom + ScaleY(6), s.left + card_w, cover.bottom + ScaleY(40)}, bold_, ink,
                DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS | DT_EDITCONTROL);
        if (item && item->GetEpisodeCount() > 0) {
          int have = 0;
          for (int n = 1; n <= std::min(item->GetEpisodeCount(), 400); ++n) have += item->IsEpisodeAvailable(n) ? 1 : 0;
          text_at(L"{} / {} on disk"_format(have, item->GetEpisodeCount()),
                  RECT{s.left, cover.bottom + ScaleY(40), s.left + card_w, cover.bottom + ScaleY(56)}, small_, dim,
                  DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
      }
      y += static_cast<int>((shows.size() + per_row - 1) / per_row) * (card_h + gap) + ScaleY(10);
    }
  }

  // Other folders as tiles
  {
    std::vector<int> dirs;
    for (size_t i = 0; i < entries_.size(); ++i)
      if (entries_[i].is_dir && entries_[i].anime_id == 0) dirs.push_back(static_cast<int>(i));
    if (!dirs.empty()) {
      section(L"Folders");
      const int tw = ScaleX(230), th = ScaleY(48);
      const int per_row = std::max(1, (width - 2 * margin + gap) / (tw + gap));
      for (size_t k = 0; k < dirs.size(); ++k) {
        const int col = static_cast<int>(k) % per_row, row = static_cast<int>(k) / per_row;
        RECT r{margin + col * (tw + gap), y + row * (th + ScaleY(10)), margin + col * (tw + gap) + tw, y + row * (th + ScaleY(10)) + th};
        hits_.push_back({Hit::Folder, r, dirs[k]});
        const RECT s = S(r);
        if (s.bottom < 0 || s.top > client.bottom) continue;
        fill_round(s, panel, ScaleX(12));
        text_at(L"\uE838", RECT{s.left + ScaleX(8), s.top, s.left + ScaleX(46), s.bottom}, glyph_, accent, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        text_at(entries_[dirs[k]].name, RECT{s.left + ScaleX(50), s.top, s.right - ScaleX(10), s.bottom}, bold_, ink,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
      }
      y += static_cast<int>((dirs.size() + per_row - 1) / per_row) * (th + ScaleY(10)) + ScaleY(14);
    }
  }

  // Episodes (videos with what the Local tab shows: group, resolution, codecs, subtitles) and other files
  for (int pass = 0; pass < 2; ++pass) {
    std::vector<int> files;
    for (size_t i = 0; i < entries_.size(); ++i) {
      const auto& e = entries_[i];
      if (e.is_dir || e.attached_sub) continue;
      if ((pass == 0) == IsVideo(e.name)) files.push_back(static_cast<int>(i));
    }
    if (files.empty()) continue;
    section(pass == 0 ? L"Episodes" : L"Files");
    const int row_h = pass == 0 ? ScaleY(50) : ScaleY(34);
    for (const int idx : files) {
      const auto& e = entries_[idx];
      RECT r{margin, y, width - margin, y + row_h - ScaleY(3)};
      hits_.push_back({Hit::File, r, idx});
      const RECT s = S(r);
      y += row_h;
      if (s.bottom < 0 || s.top > client.bottom) continue;
      fill_round(s, panel, ScaleX(10));
      const bool video = IsVideo(e.name), sub = IsSubtitle(e.name);
      text_at(video ? L"\uE714" : sub ? L"\uE8C1" : L"\uE7C3", RECT{s.left + ScaleX(8), s.top, s.left + ScaleX(40), s.bottom}, glyph_,
              video ? accent : dim, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
      const int right = s.right - ScaleX(12);
      text_at(FormatDate(e.modified), RECT{right - ScaleX(90), s.top, right, s.bottom}, small_, dim, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
      text_at(FormatSize(e.size), RECT{right - ScaleX(190), s.top, right - ScaleX(96), s.bottom}, small_, dim, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
      if (pass == 0) {
        text_at(e.name, RECT{s.left + ScaleX(46), s.top + ScaleY(5), right - ScaleX(200), s.top + ScaleY(25)}, font_, ink,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        std::wstring detail;
        const auto it = details_.find(e.name);
        if (it != details_.end()) {
          const auto& d = it->second;
          const auto add = [&](const std::wstring& part) { if (!part.empty()) detail += (detail.empty() ? L"" : L"  ·  ") + part; };
          if (!d.episode.empty()) add(L"Ep " + d.episode);
          add(d.group);
          add(d.resolution);
          add(d.video);
          add(d.audio);
          std::wstring subs = d.embedded_subtitles;
          for (const auto& sf : d.subtitles) subs += (subs.empty() ? L"" : L", ") + std::wstring(L"file: ") + sf;
          add(subs.empty() ? L"no subtitles" : L"subs: " + subs);
        } else if (details_loading_) {
          detail = L"reading...";
        }
        const bool ja = it != details_.end() && organize::HasJapaneseSubtitles(it->second);
        text_at(detail, RECT{s.left + ScaleX(46), s.top + ScaleY(26), right - ScaleX(200) - (ja ? ScaleX(40) : 0), s.bottom - ScaleY(2)}, small_, dim,
                DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (ja) {
          RECT chip{right - ScaleX(238), s.top + ScaleY(26), right - ScaleX(198), s.top + ScaleY(44)};
          fill_round(chip, accent, ScaleX(10));
          text_at(L"JA", chip, small_, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
      } else {
        text_at(sub ? L"Subtitle" : L"File", RECT{right - ScaleX(270), s.top, right - ScaleX(196), s.bottom}, small_, dim, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        text_at(e.name, RECT{s.left + ScaleX(46), s.top, right - ScaleX(280), s.bottom}, font_, ink, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
      }
    }
    y += ScaleY(10);
  }
  if (!loading_ && !failed_ && entries_.empty()) {
    RECT r{margin, y, width - margin, y + ScaleY(24)};
    text_at(L"This folder is empty.", S(r), font_, dim, DT_LEFT | DT_SINGLELINE);
    y += ScaleY(30);
  }
  content_height_ = y + ScaleY(20);
  UpdateScrollbar(client.bottom);
  if (missing_cover_) ::SetTimer(view_, kCoverTimer, 2000, nullptr);
}

void LibraryDialog::Activate(const Hit& hit, bool double_click) {
  switch (hit.kind) {
    case Hit::Back:
      DlgMain.navigation.GoBack();
      break;
    case Hit::Seasons:
      DlgMain.navigation.SetCurrentPage(kSidebarItemSeasons);
      break;
    case Hit::Up:
      if (path_ != RootPath() && path_.has_parent_path()) {
        history_.push_back(path_);
        path_ = path_.parent_path();
        scroll_ = 0;
        Reload();
        DlgMain.navigation.Record();
      }
      break;
    case Hit::Crumb: {
      // value = depth below the library folder (0 = the folder itself)
      fs::path target = RootPath();
      const auto rel = path_.lexically_relative(target);
      int depth = 0;
      for (const auto& part : rel) {
        if (depth >= hit.value) break;
        if (part == L"." || part.empty()) continue;
        target /= part;
        ++depth;
      }
      NavigateTo(target);
      break;
    }
    case Hit::Root:
      SetRoot(hit.value);
      if (DlgMain.IsWindow()) DlgMain.SelectLibraryRoot(hit.value);
      break;
    case Hit::Folder:
      NavigateTo(PathOf(entries_[hit.value]));
      break;
    case Hit::File:
      if (double_click) ::ShellExecuteW(nullptr, L"open", PathOf(entries_[hit.value]).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      break;
  }
}

void LibraryDialog::OnContextMenu(POINT pt) {
  const POINT content{pt.x, pt.y + scroll_};
  for (const auto& hit : hits_) {
    if ((hit.kind != Hit::Folder && hit.kind != Hit::File) || !::PtInRect(&hit.rect, content)) continue;
    const Entry entry = entries_[hit.value];
    const fs::path path = PathOf(entry);
    const HMENU menu = ::CreatePopupMenu();
    ::AppendMenuW(menu, MF_STRING, kOpen, entry.is_dir ? L"Open" : L"Play / open");
    if (entry.is_dir && entry.anime_id > 0) ::AppendMenuW(menu, MF_STRING, kAnimePage, L"Anime page");
    if (entry.is_dir || IsVideo(entry.name)) ::AppendMenuW(menu, MF_STRING, kSubs, L"Fetch Japanese subtitles...");
    ::AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu, MF_STRING, kExplorer, L"Show in Explorer");
    ::AppendMenuW(menu, MF_STRING, kCopy, L"Copy path");
    POINT screen = pt;
    ::ClientToScreen(view_, &screen);
    const int cmd = ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0, view_, nullptr);
    ::DestroyMenu(menu);
    switch (cmd) {
      case kOpen:
        if (entry.is_dir) NavigateTo(path);
        else ::ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
      case kAnimePage:
        DlgAnimePage.Open(entry.anime_id);
        break;
      case kExplorer: {
        const std::wstring args = entry.is_dir ? L"\"" + path.wstring() + L"\"" : L"/select,\"" + path.wstring() + L"\"";
        ::ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
        break;
      }
      case kCopy:
        CopyText(view_, path.wstring());
        break;
      case kSubs:
        if (!entry.is_dir) {
          FetchJapaneseSubtitles({path.wstring()}, nullptr, entry.anime_id ? GetSubtitleGroups(entry.anime_id) : std::vector<std::wstring>{});
        } else {
          const int anime_id = entry.anime_id;
          base::GuardedThread([path, anime_id]() {
            std::vector<std::wstring> videos;
            std::error_code ec;
            for (fs::recursive_directory_iterator it(path, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
                 it.increment(ec))
              if (it->is_regular_file(ec) && IsVideo(it->path().filename().wstring())) videos.push_back(it->path().wstring());
            PostToUi([videos = std::move(videos), anime_id]() {
              if (!videos.empty())
                FetchJapaneseSubtitles(videos, nullptr, anime_id ? GetSubtitleGroups(anime_id) : std::vector<std::wstring>{});
            });
          }, [](const std::string& what) {
            PostToUi([what]() { ShowStopped(what); });
          }).detach();
        }
        break;
    }
    return;
  }
}

LRESULT LibraryDialog::ViewProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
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
        case SB_TOP: pos = 0; break;
        case SB_BOTTOM: pos = si.nMax; break;
      }
      ScrollTo(pos);
      return 0;
    }
    case WM_MOUSEWHEEL:
      ScrollTo(scroll_ - GET_WHEEL_DELTA_WPARAM(wparam) * ScaleY(60) / WHEEL_DELTA);
      return 0;
    case WM_GETDLGCODE:
      return DLGC_WANTARROWS;
    case WM_XBUTTONUP:
      if (HIWORD(wparam) == XBUTTON2) DlgMain.navigation.GoForward();
      else DlgMain.navigation.GoBack();
      return TRUE;
    case WM_KEYDOWN:
      if (wparam == VK_BACK || wparam == VK_BROWSER_BACK) Activate({Hit::Back, {}, 0}, false);
      else if (wparam == VK_F5) Reload();
      else {
        RECT client{};
        ::GetClientRect(hwnd, &client);
        switch (wparam) {
          case VK_UP: ScrollTo(scroll_ - ScaleY(30)); break;
          case VK_DOWN: ScrollTo(scroll_ + ScaleY(30)); break;
          case VK_PRIOR: ScrollTo(scroll_ - client.bottom); break;
          case VK_NEXT: ScrollTo(scroll_ + client.bottom); break;
          case VK_HOME: ScrollTo(0); break;
          case VK_END: ScrollTo(content_height_); break;
        }
      }
      return 0;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
      ::SetFocus(hwnd);
      const POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam) + scroll_};
      for (const auto hit : std::vector<Hit>(hits_)) {  // copy: navigating repaints and rebuilds the list
        if (!::PtInRect(&hit.rect, pt)) continue;
        if (hit.kind == Hit::File && message == WM_LBUTTONDOWN) return 0;
        Activate(hit, message == WM_LBUTTONDBLCLK);
        return 0;
      }
      return 0;
    }
    case WM_RBUTTONUP:
      OnContextMenu({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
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

}  // namespace ui
