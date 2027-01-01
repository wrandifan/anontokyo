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

#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <vsstyle.h>

#include <string>

#include "base/gfx.h"

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "comctl32.lib")

namespace ui {
namespace dark {

namespace {

bool g_enabled = false;
HHOOK g_hook = nullptr;
HBRUSH g_background_brush = nullptr;
HBRUSH g_surface_brush = nullptr;
COLORREF g_accent = 0;
ULONGLONG g_accent_read = 0;  // GetTickCount64; 0 = read again

constexpr COLORREF kBackground = RGB(32, 32, 32);
constexpr COLORREF kSurface = RGB(43, 43, 43);
constexpr COLORREF kText = RGB(228, 228, 228);
constexpr COLORREF kDimText = RGB(165, 165, 165);

bool SystemPrefersDark() {
  DWORD value = 1, size = sizeof(value);
  if (::RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
    return false;
  return value == 0;
}

std::wstring ClassOf(HWND hwnd) {
  wchar_t name[64] = L"";
  ::GetClassNameW(hwnd, name, 64);
  return name;
}

bool Is(const std::wstring& a, const wchar_t* b) { return ::_wcsicmp(a.c_str(), b) == 0; }

void TitleBar(HWND hwnd) {
  const BOOL on = TRUE;
  ::DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &on, sizeof(on));
}

void ThemeControl(HWND hwnd);

// Undocumented messages Windows sends to let a window draw its own menu bar
constexpr UINT WM_UAHDRAWMENU = 0x91;
constexpr UINT WM_UAHDRAWMENUITEM = 0x92;
struct UahMenu { HMENU menu; HDC hdc; DWORD flags; };
struct UahMenuItem { int position; char metrics[32 + 20]; };
struct UahDrawMenuItem { DRAWITEMSTRUCT dis; UahMenu menu; UahMenuItem item; };

void PaintMenuBarLine(HWND hwnd) {
  if (!::GetMenu(hwnd)) return;
  RECT client, window;
  ::GetClientRect(hwnd, &client);
  ::MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&client), 2);
  ::GetWindowRect(hwnd, &window);
  ::OffsetRect(&client, -window.left, -window.top);
  RECT line = client;
  line.bottom = line.top;
  line.top--;
  if (const HDC hdc = ::GetWindowDC(hwnd)) {
    ::FillRect(hdc, &line, g_background_brush);
    ::ReleaseDC(hwnd, hdc);
  }
}

LRESULT CALLBACK TabProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR) {
  switch (message) {
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      const HDC hdc = ::BeginPaint(hwnd, &ps);
      RECT client;
      ::GetClientRect(hwnd, &client);
      ::FillRect(hdc, &client, g_background_brush);
      const HFONT font = reinterpret_cast<HFONT>(::SendMessageW(hwnd, WM_GETFONT, 0, 0));
      const HGDIOBJ old_font = ::SelectObject(hdc, font ? font : ::GetStockObject(DEFAULT_GUI_FONT));
      ::SetBkMode(hdc, TRANSPARENT);
      const int count = TabCtrl_GetItemCount(hwnd), selected = TabCtrl_GetCurSel(hwnd);
      for (int i = 0; i < count; ++i) {
        RECT rc;
        if (!TabCtrl_GetItemRect(hwnd, i, &rc)) continue;
        wchar_t text[128] = L"";
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = text;
        item.cchTextMax = 128;
        TabCtrl_GetItem(hwnd, i, &item);
        const HBRUSH brush = ::CreateSolidBrush(i == selected ? RGB(62, 62, 62) : kBackground);
        ::FillRect(hdc, &rc, brush);
        ::DeleteObject(brush);
        ::SetTextColor(hdc, kText);
        ::DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
      }
      ::SelectObject(hdc, old_font);
      ::EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_NCDESTROY:
      ::RemoveWindowSubclass(hwnd, TabProc, 2);
      break;
  }
  return ::DefSubclassProc(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK HeaderProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR) {
  switch (message) {
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      const HDC hdc = ::BeginPaint(hwnd, &ps);
      RECT client;
      ::GetClientRect(hwnd, &client);
      const HBRUSH back = ::CreateSolidBrush(RGB(48, 48, 48));
      ::FillRect(hdc, &client, back);
      ::DeleteObject(back);
      const HFONT font = reinterpret_cast<HFONT>(::SendMessageW(hwnd, WM_GETFONT, 0, 0));
      const HGDIOBJ old_font = ::SelectObject(hdc, font ? font : ::GetStockObject(DEFAULT_GUI_FONT));
      ::SetBkMode(hdc, TRANSPARENT);
      ::SetTextColor(hdc, kText);
      const HPEN pen = ::CreatePen(PS_SOLID, 1, RGB(80, 80, 80));
      const HGDIOBJ old_pen = ::SelectObject(hdc, pen);
      const int count = Header_GetItemCount(hwnd);
      for (int i = 0; i < count; ++i) {
        RECT rc;
        if (!Header_GetItemRect(hwnd, i, &rc)) continue;
        wchar_t text[256] = L"";
        HDITEMW item{};
        item.mask = HDI_TEXT | HDI_FORMAT;
        item.pszText = text;
        item.cchTextMax = 256;
        Header_GetItem(hwnd, i, &item);
        ::MoveToEx(hdc, rc.right - 1, rc.top + ScaleY(3), nullptr);
        ::LineTo(hdc, rc.right - 1, rc.bottom - ScaleY(3));
        RECT tr = rc;
        tr.left += ScaleX(6);
        tr.right -= ScaleX(6);
        if (item.fmt & (HDF_SORTUP | HDF_SORTDOWN)) {  // small triangle at the right edge
          const int cx = rc.right - ScaleX(12), cy = (rc.top + rc.bottom) / 2;
          const bool up = (item.fmt & HDF_SORTUP) != 0;
          const int base_y = cy + (up ? ScaleY(2) : -ScaleY(2));
          POINT tri[3] = {{cx - ScaleX(4), base_y}, {cx + ScaleX(4), base_y}, {cx, cy + (up ? -ScaleY(3) : ScaleY(3))}};
          const HBRUSH b = ::CreateSolidBrush(kDimText);
          const HGDIOBJ ob = ::SelectObject(hdc, b);
          ::Polygon(hdc, tri, 3);
          ::SelectObject(hdc, ob);
          ::DeleteObject(b);
          tr.right -= ScaleX(14);
        }
        UINT flags = DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS;
        const int align = item.fmt & HDF_JUSTIFYMASK;
        flags |= align == HDF_RIGHT ? DT_RIGHT : align == HDF_CENTER ? DT_CENTER : DT_LEFT;
        ::DrawTextW(hdc, text, -1, &tr, flags);
      }
      ::SelectObject(hdc, old_pen);
      ::DeleteObject(pen);
      ::SelectObject(hdc, old_font);
      ::EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_NCDESTROY:
      ::RemoveWindowSubclass(hwnd, HeaderProc, 4);
      break;
  }
  return ::DefSubclassProc(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK StatusProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR) {
  switch (message) {
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT: {
      PAINTSTRUCT ps;
      const HDC hdc = ::BeginPaint(hwnd, &ps);
      RECT client;
      ::GetClientRect(hwnd, &client);
      ::FillRect(hdc, &client, g_background_brush);
      const HFONT font = reinterpret_cast<HFONT>(::SendMessageW(hwnd, WM_GETFONT, 0, 0));
      const HGDIOBJ old_font = ::SelectObject(hdc, font ? font : ::GetStockObject(DEFAULT_GUI_FONT));
      ::SetBkMode(hdc, TRANSPARENT);
      ::SetTextColor(hdc, kText);
      const int parts = static_cast<int>(::SendMessageW(hwnd, SB_GETPARTS, 0, 0));
      for (int i = 0; i < parts; ++i) {
        RECT rc;
        if (!::SendMessageW(hwnd, SB_GETRECT, i, reinterpret_cast<LPARAM>(&rc))) continue;
        const int length = LOWORD(::SendMessageW(hwnd, SB_GETTEXTLENGTHW, i, 0));
        std::wstring text(length + 1, L'\0');
        ::SendMessageW(hwnd, SB_GETTEXTW, i, reinterpret_cast<LPARAM>(text.data()));
        rc.left += 6;
        ::DrawTextW(hdc, text.c_str(), -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
      }
      ::SelectObject(hdc, old_font);
      ::EndPaint(hwnd, &ps);
      return 0;
    }
    case WM_NCDESTROY:
      ::RemoveWindowSubclass(hwnd, StatusProc, 3);
      break;
  }
  return ::DefSubclassProc(hwnd, message, wparam, lparam);
}

LRESULT CALLBACK ContainerProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR) {
  switch (message) {
    case WM_CTLCOLORDLG:
      return reinterpret_cast<LRESULT>(g_background_brush);
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
      const HDC hdc = reinterpret_cast<HDC>(wparam);
      const HWND control = reinterpret_cast<HWND>(lparam);
      ::SetTextColor(hdc, control && !::IsWindowEnabled(control) ? kDimText : kText);
      ::SetBkColor(hdc, kBackground);
      return reinterpret_cast<LRESULT>(g_background_brush);
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
      const HDC hdc = reinterpret_cast<HDC>(wparam);
      const HWND control = reinterpret_cast<HWND>(lparam);
      ::SetTextColor(hdc, control && !::IsWindowEnabled(control) ? kDimText : kText);
      ::SetBkColor(hdc, kSurface);
      return reinterpret_cast<LRESULT>(g_surface_brush);
    }
    case WM_ERASEBKGND: {
      RECT rc;
      ::GetClientRect(hwnd, &rc);
      ::FillRect(reinterpret_cast<HDC>(wparam), &rc, g_background_brush);
      return 1;
    }
    case WM_NOTIFY: {
      // Toolbar button text is drawn in a fixed dark grey by the theme: ask for light text instead
      const auto* header = reinterpret_cast<NMHDR*>(lparam);
      if (header && header->code == NM_CUSTOMDRAW && ::IsWindow(header->hwndFrom) &&
          Is(ClassOf(header->hwndFrom), L"ToolbarWindow32")) {
        auto* draw = reinterpret_cast<NMTBCUSTOMDRAW*>(lparam);
        if (draw->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        if (draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
          draw->clrText = kText;
          draw->clrTextHighlight = kText;
          return TBCDRF_USECDCOLORS;
        }
      }
      break;
    }
    case WM_UAHDRAWMENU: {
      const auto* menu = reinterpret_cast<UahMenu*>(lparam);
      MENUBARINFO info{sizeof(info)};
      if (!::GetMenuBarInfo(hwnd, OBJID_MENU, 0, &info)) break;
      RECT window, rc = info.rcBar;
      ::GetWindowRect(hwnd, &window);
      ::OffsetRect(&rc, -window.left, -window.top);
      ::FillRect(menu->hdc, &rc, g_background_brush);
      return 1;
    }
    case WM_UAHDRAWMENUITEM: {
      const auto* draw = reinterpret_cast<UahDrawMenuItem*>(lparam);
      wchar_t text[128] = L"";
      MENUITEMINFOW info{sizeof(info)};
      info.fMask = MIIM_STRING;
      info.dwTypeData = text;
      info.cch = 127;
      ::GetMenuItemInfoW(draw->menu.menu, draw->item.position, TRUE, &info);
      const UINT state = draw->dis.itemState;
      const COLORREF fill = (state & (ODS_HOTLIGHT | ODS_SELECTED)) ? RGB(66, 66, 66) : kBackground;
      const HBRUSH brush = ::CreateSolidBrush(fill);
      ::FillRect(draw->menu.hdc, &draw->dis.rcItem, brush);
      ::DeleteObject(brush);
      ::SetBkMode(draw->menu.hdc, TRANSPARENT);
      ::SetTextColor(draw->menu.hdc, kText);
      DWORD flags = DT_CENTER | DT_SINGLELINE | DT_VCENTER;
      if (state & ODS_NOACCEL) flags |= DT_HIDEPREFIX;
      RECT item_rect = draw->dis.rcItem;
      ::DrawTextW(draw->menu.hdc, text, -1, &item_rect, flags);
      return 1;
    }
    case WM_NCPAINT:
    case WM_NCACTIVATE: {
      const LRESULT result = ::DefSubclassProc(hwnd, message, wparam, lparam);
      PaintMenuBarLine(hwnd);
      return result;
    }
    case WM_SHOWWINDOW:
      if (wparam) ::EnumChildWindows(hwnd, [](HWND child, LPARAM) -> BOOL { ThemeControl(child); return TRUE; }, 0);
      break;
    case WM_NCDESTROY:
      ::RemoveWindowSubclass(hwnd, ContainerProc, 1);
      break;
  }
  return ::DefSubclassProc(hwnd, message, wparam, lparam);
}

void MakeContainer(HWND hwnd) {
  if (!::GetWindowSubclass(hwnd, ContainerProc, 1, nullptr)) ::SetWindowSubclass(hwnd, ContainerProc, 1, 0);
  if (!(::GetWindowLongW(hwnd, GWL_STYLE) & WS_CHILD)) TitleBar(hwnd);
}

void ThemeControl(HWND hwnd) {
  const auto cls = ClassOf(hwnd);
  if (Is(cls, L"Button")) {
    const auto type = ::GetWindowLongW(hwnd, GWL_STYLE) & BS_TYPEMASK;
    if (type == BS_PUSHBUTTON || type == BS_DEFPUSHBUTTON || type == BS_SPLITBUTTON || type == BS_DEFSPLITBUTTON ||
        type == BS_COMMANDLINK || type == BS_DEFCOMMANDLINK)
      ::SetWindowTheme(hwnd, L"DarkMode_Explorer", nullptr);
    else
      ::SetWindowTheme(hwnd, L"", L"");  // classic drawing follows the text colour we return
  } else if (Is(cls, L"Edit") || Is(cls, L"ComboBox") || Is(cls, L"ComboBoxEx32")) {
    ::SetWindowTheme(hwnd, L"DarkMode_CFD", L"Explorer");
  } else if (Is(cls, L"SysListView32")) {
    ::SetWindowTheme(hwnd, L"DarkMode_Explorer", nullptr);
    ListView_SetBkColor(hwnd, kSurface);
    ListView_SetTextBkColor(hwnd, kSurface);
    ListView_SetTextColor(hwnd, kText);
  } else if (Is(cls, L"SysHeader32")) {
    ::SetWindowTheme(hwnd, L"DarkMode_ItemsView", nullptr);
    if (!::GetWindowSubclass(hwnd, HeaderProc, 4, nullptr)) ::SetWindowSubclass(hwnd, HeaderProc, 4, 0);
  } else if (Is(cls, L"SysTreeView32")) {
    ::SetWindowTheme(hwnd, L"DarkMode_Explorer", nullptr);
    TreeView_SetBkColor(hwnd, kSurface);
    TreeView_SetTextColor(hwnd, kText);
  } else if (Is(cls, L"ReBarWindow32")) {
    ::SendMessageW(hwnd, RB_SETBKCOLOR, 0, kBackground);
    ::SendMessageW(hwnd, RB_SETTEXTCOLOR, 0, kText);
    if (!::GetWindowSubclass(hwnd, ContainerProc, 1, nullptr)) ::SetWindowSubclass(hwnd, ContainerProc, 1, 0);
  } else if (Is(cls, L"msctls_statusbar32")) {
    if (!::GetWindowSubclass(hwnd, StatusProc, 3, nullptr)) ::SetWindowSubclass(hwnd, StatusProc, 3, 0);
  } else if (Is(cls, L"SysTabControl32")) {
    if (!::GetWindowSubclass(hwnd, TabProc, 2, nullptr)) ::SetWindowSubclass(hwnd, TabProc, 2, 0);
  } else if (Is(cls, L"ToolbarWindow32")) {
    ::SetWindowTheme(hwnd, L"DarkMode_Explorer", nullptr);
    // the search box sits inside a toolbar, which has to answer its colour messages
    if (!::GetWindowSubclass(hwnd, ContainerProc, 1, nullptr)) ::SetWindowSubclass(hwnd, ContainerProc, 1, 0);
  } else if ( Is(cls, L"msctls_trackbar32") ||
             Is(cls, L"msctls_updown32") || Is(cls, L"ScrollBar") || Is(cls, L"SysDateTimePick32") ||
             Is(cls, L"SysMonthCal32")) {
    ::SetWindowTheme(hwnd, L"DarkMode_Explorer", nullptr);
  } else if (Is(cls, L"#32770")) {
    MakeContainer(hwnd);
  }
}

LRESULT CALLBACK HookProc(int code, WPARAM wparam, LPARAM lparam) {
  if (code == HC_ACTION) {
    const auto* msg = reinterpret_cast<CWPRETSTRUCT*>(lparam);
    switch (msg->message) {
      case WM_SETTINGCHANGE:
      case WM_DWMCOLORIZATIONCOLORCHANGED:
        g_accent_read = 0;
        break;
      case WM_CREATE:
        ThemeControl(msg->hwnd);
        // top-level windows and windows that hold controls (not the standard control classes)
        if (!::GetWindowSubclass(msg->hwnd, ContainerProc, 1, nullptr)) {
          const auto cls = ClassOf(msg->hwnd);
          if (!::IsWindow(::GetParent(msg->hwnd)) || Is(cls, L"#32770") ||
              ::wcsncmp(cls.c_str(), L"Anontokyo", 9) == 0 || ::wcsncmp(cls.c_str(), L"Taiga", 5) == 0)
            MakeContainer(msg->hwnd);
        }
        break;
      case WM_INITDIALOG:
        MakeContainer(msg->hwnd);
        ::EnumChildWindows(msg->hwnd, [](HWND child, LPARAM) -> BOOL { ThemeControl(child); return TRUE; }, 0);
        break;
    }
  }
  return ::CallNextHookEx(g_hook, code, wparam, lparam);
}

}  // namespace

void Init(const std::wstring& mode) {
  const bool dark = mode == L"dark" || (mode != L"light" && SystemPrefersDark());
  if (!dark) return;
  g_enabled = true;
  g_background_brush = ::CreateSolidBrush(kBackground);
  g_surface_brush = ::CreateSolidBrush(kSurface);

  // Undocumented uxtheme entries (ordinals 135 and 136) that turn menus and scroll bars dark
  if (const HMODULE uxtheme = ::LoadLibraryW(L"uxtheme.dll")) {
    using SetPreferredAppModeFn = int(WINAPI*)(int);
    using FlushMenuThemesFn = void(WINAPI*)();
    if (const auto set_mode = reinterpret_cast<SetPreferredAppModeFn>(::GetProcAddress(uxtheme, MAKEINTRESOURCEA(135))))
      set_mode(2);  // ForceDark
    if (const auto flush = reinterpret_cast<FlushMenuThemesFn>(::GetProcAddress(uxtheme, MAKEINTRESOURCEA(136))))
      flush();
  }
  g_hook = ::SetWindowsHookExW(WH_CALLWNDPROCRET, HookProc, nullptr, ::GetCurrentThreadId());
}

bool Enabled() { return g_enabled; }

void Reapply(HWND hwnd) {
  if (!Enabled() || !hwnd) return;
  ThemeControl(hwnd);
  ::EnumChildWindows(hwnd, [](HWND child, LPARAM) -> BOOL { ThemeControl(child); return TRUE; }, 0);
}
COLORREF Background() { return kBackground; }
COLORREF Surface() { return kSurface; }
COLORREF Text() { return kText; }
COLORREF DimText() { return kDimText; }

COLORREF Accent() {
  // Read at most every few seconds: this is called while painting. The hook (dark mode only) makes a
  // change show at once.
  const ULONGLONG now = ::GetTickCount64();
  if (g_accent_read && now - g_accent_read < 5000) return g_accent;
  g_accent_read = now;
  DWORD value = 0, size = sizeof(value);
  if (::RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM", L"AccentColor", RRF_RT_REG_DWORD, nullptr, &value,
                     &size) == ERROR_SUCCESS)
    g_accent = RGB(value & 0xFF, (value >> 8) & 0xFF, (value >> 16) & 0xFF);  // stored as AABBGGRR
  else
    g_accent = RGB(0, 120, 215);
  return g_accent;
}

COLORREF AccentText() {
  const COLORREF accent = Accent();
  const int luminance = (GetRValue(accent) * 299 + GetGValue(accent) * 587 + GetBValue(accent) * 114) / 1000;
  return luminance > 150 ? RGB(0, 0, 0) : RGB(255, 255, 255);
}

COLORREF Adapt(COLORREF light) {
  if (!g_enabled) return light;
  const int r = GetRValue(light), g = GetGValue(light), b = GetBValue(light);
  if ((r + g + b) / 3 < 150) return light;  // already a mid or dark colour
  return RGB(r * 22 / 100, g * 22 / 100, b * 22 / 100);
}

COLORREF SysColor(int index) {
  if (!g_enabled) return ::GetSysColor(index);
  switch (index) {
    case COLOR_WINDOW: return kSurface;
    case COLOR_WINDOWTEXT: case COLOR_BTNTEXT: case COLOR_MENUTEXT: case COLOR_CAPTIONTEXT: return kText;
    case COLOR_3DFACE: case COLOR_MENU: case COLOR_APPWORKSPACE: case COLOR_ACTIVECAPTION: case COLOR_INACTIVECAPTION:
      return kBackground;
    case COLOR_GRAYTEXT: return kDimText;
    case COLOR_HIGHLIGHT: return RGB(77, 163, 255);  // used as link/accent text in the lists
    case COLOR_3DSHADOW: case COLOR_ACTIVEBORDER: case COLOR_INACTIVEBORDER: case COLOR_3DDKSHADOW: return RGB(80, 80, 80);
    case COLOR_3DHIGHLIGHT: case COLOR_3DLIGHT: return RGB(60, 60, 60);
    default: return ::GetSysColor(index);
  }
}

}  // namespace dark
}  // namespace ui
