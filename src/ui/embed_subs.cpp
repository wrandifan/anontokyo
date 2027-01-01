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

#include "ui/embed_subs.h"
#include "organize/operation_lock.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <memory>
#include <set>
#include <thread>

#include "base/file.h"
#include "base/format.h"
#include "base/guarded_thread.h"
#include "base/json.h"
#include "base/string.h"
#include "taiga/path.h"
#include "ui/hato.h"
#include "ui/dlg/dlg_main.h"
#include "ui/tasks.h"
#include "ui/ui.h"

namespace ui {

namespace {

namespace fs = std::filesystem;

std::atomic<bool> busy{false};

struct Item {
  fs::path video, subtitle;
  uint64_t size = 0;
};

struct Probe {
  bool ok = false;
  double duration = 0;  // seconds
  int subtitle_tracks = 0;
  bool has_japanese = false;
};

struct Entry {
  fs::path video, backup, subtitle, subtitle_backup;
};

std::wstring Lower(std::wstring s) {
  for (auto& c : s) c = static_cast<wchar_t>(::towlower(c));
  return s;
}

fs::path MkvmergeExe() {
  wchar_t buffer[MAX_PATH * 4];
  const DWORD n = ::GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
  return fs::path(std::wstring(buffer, n)).parent_path() / L"mkvtoolnix" / L"mkvmerge.exe";
}

// Runs mkvmerge, returns everything it printed and its exit code (negative if it did not start or hung).
int RunMkvmerge(const std::wstring& arguments, std::string& output) {
  const auto exe = MkvmergeExe();
  // mkvmerge reports progress all the time while muxing, so a long silence means it is stuck
  return RunHidden(L"\"" + exe.wstring() + L"\" --ui-language en " + arguments, exe.parent_path().wstring(),
                   15 * 60 * 1000, 6 * 60 * 60 * 1000,
                   [&output](const char* data, size_t size) { output.append(data, size); });
}

Probe ProbeFile(const fs::path& file) {
  Probe probe;
  std::string out;
  const int code = RunMkvmerge(L"-J \"" + file.wstring() + L"\"", out);
  if (code < 0 || code > 1)
    return probe;
  Json json;
  if (!JsonParseString(out, json) || !json.is_object())
    return probe;
  try {
    if (json.contains("container") && json["container"].contains("properties") &&
        json["container"]["properties"].contains("duration"))
      probe.duration = json["container"]["properties"]["duration"].get<double>() / 1e9;
    if (json.contains("tracks")) {
      for (const auto& t : json["tracks"]) {
        if (t.value("type", "") != "subtitles") continue;
        ++probe.subtitle_tracks;
        const auto& props = t["properties"];
        std::string lang = props.value("language", "");
        const std::string ietf = props.value("language_ietf", "");
        if (lang == "jpn" || lang == "ja" || ietf == "ja" || ietf.rfind("ja-", 0) == 0)
          probe.has_japanese = true;
      }
    }
  } catch (...) {
    return probe;
  }
  probe.ok = probe.duration > 0;
  return probe;
}

constexpr const wchar_t* kTemporarySuffix = L".anontokyo-tmp.mkv";

bool IsTemporary(const fs::path& file) {
  const auto name = Lower(file.filename().wstring());
  const std::wstring suffix = kTemporarySuffix;
  return name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// What an interrupted run may have left behind in the folders of `files`. Only reported, never touched.
std::vector<std::wstring> FindLeftovers(const std::vector<organize::LocalFile>& files) {
  std::set<fs::path> folders;
  for (const auto& file : files) folders.insert(fs::path(file.path).parent_path());
  std::vector<std::wstring> found;
  for (const auto& folder : folders) {
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
      if (!IsTemporary(it->path())) continue;
      const auto name = it->path().filename().wstring();
      const auto video = folder / (name.substr(0, name.size() - std::wstring(kTemporarySuffix).size()) + L".mkv");
      std::error_code e;
      std::wstring note = it->path().wstring() + L" (unfinished new file)";
      if (!fs::exists(video, e) && fs::exists(folder / L"Originals" / video.filename(), e))
        note += L"; the video is missing here, its original is in \"Originals\"";
      found.push_back(note);
    }
  }
  return found;
}

std::wstring DescribeLeftovers(const std::vector<std::wstring>& leftovers) {
  if (leftovers.empty()) return L"";
  std::wstring text = L"\nLeft over from an interrupted run (nothing was deleted, please check):\n";
  for (size_t i = 0; i < leftovers.size() && i < 5; ++i) text += L"  " + leftovers[i] + L"\n";
  if (leftovers.size() > 5) text += L"  ... and {} more\n"_format(leftovers.size() - 5);
  return text;
}

bool IsJapaneseTag(const std::wstring& tag) {
  const auto t = Lower(tag);
  return t == L"ja" || t == L"jp" || t == L"jap" || t == L"jpn";
}

std::vector<Item> FindItems(const std::vector<organize::LocalFile>& files) {
  std::vector<Item> items;
  for (const auto& file : files) {
    const fs::path video(file.path);
    if (Lower(video.extension().wstring()) != L".mkv") continue;
    if (IsTemporary(video)) continue;
    for (const auto& sub : file.subtitles) {  // "ja.ass"
      const auto dot = sub.find(L'.');
      if (dot == std::wstring::npos || !IsJapaneseTag(sub.substr(0, dot))) continue;
      const auto ext = Lower(sub.substr(sub.rfind(L'.')));
      if (ext != L".ass" && ext != L".ssa" && ext != L".srt") continue;
      if (sub.find(L'.', dot + 1) != sub.rfind(L'.')) continue;  // only "<tag>.<ext>"
      Item item;
      item.video = video;
      item.subtitle = video.parent_path() / (video.stem().wstring() + L"." + sub);
      item.size = file.size;
      items.push_back(item);
      break;
    }
  }
  return items;
}

// The undo log of one run, saved again before every swap so an interrupted run is still recorded.
class UndoLog {
public:
  // Records the swap that is about to happen. False when the log could not be written.
  bool Add(const Entry& entry) {
    entries_.push_back(entry);
    if (Save()) return true;
    entries_.pop_back();
    return false;
  }
  void Update(const Entry& entry) { entries_.back() = entry; Save(); }
  void DropLast() { entries_.pop_back(); Save(); }
  bool written() const { return written_; }

private:
  bool Save() {
    std::error_code ec;
    if (path_.empty()) {
      const auto dir = fs::path(taiga::GetPath(taiga::Path::Data)) / L"undo";
      fs::create_directories(dir, ec);
      const auto now = std::time(nullptr);
      wchar_t stamp[32];
      std::tm tm{};
      localtime_s(&tm, &now);
      std::wcsftime(stamp, std::size(stamp), L"%Y%m%d-%H%M%S", &tm);
      path_ = dir / (L"embed-" + std::wstring(stamp) + L".json");
      for (int i = 2; fs::exists(path_, ec) && i < 1000; ++i)
        path_ = dir / (L"embed-" + std::wstring(stamp) + L"-" + std::to_wstring(i) + L".json");
    }
    Json json = Json::object();
    json["kind"] = "embed-subtitles";
    json["note"] = "To undo: move 'backup' back over 'video' and 'subtitle_backup' back to 'subtitle' "
                   "(where the backup exists).";
    json["entries"] = Json::array();
    for (const auto& e : entries_) {
      Json item = Json::object();
      item["video"] = WstrToStr(e.video.wstring());
      item["backup"] = WstrToStr(e.backup.wstring());
      item["subtitle"] = WstrToStr(e.subtitle.wstring());
      item["subtitle_backup"] = WstrToStr(e.subtitle_backup.wstring());
      json["entries"].push_back(item);
    }
    const auto text = json.dump(1);
    const auto temp = fs::path(path_.wstring() + L".part");
    if (!SaveToFile(text, temp.wstring()) || fs::file_size(temp, ec) != text.size() ||
        !::MoveFileExW(temp.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
      return false;
    written_ = true;
    return true;
  }

  fs::path path_;
  std::vector<Entry> entries_;
  bool written_ = false;
};

// Embeds one subtitle. Returns an empty string on success or a message.
std::wstring EmbedOne(const Item& item, Entry& entry, UndoLog& log) {
  std::error_code ec;
  if (!fs::exists(item.video, ec) || !fs::exists(item.subtitle, ec))
    return L"file is gone";
  const auto tmp = item.video.parent_path() / (item.video.stem().wstring() + kTemporarySuffix);
  if (fs::exists(tmp, ec))
    return L"a temporary file of an interrupted run is in the way ({}); check and remove it"_format(tmp.filename().wstring());

  const auto before = ProbeFile(item.video);
  if (!before.ok) return L"could not read the video";
  if (before.has_japanese) return L"already has a Japanese track";

  std::string out;
  const int code = RunMkvmerge(L"-o \"" + tmp.wstring() + L"\" \"" + item.video.wstring() +
                               L"\" --language 0:ja --track-name 0:Japanese --sub-charset 0:UTF-8 \"" +
                               item.subtitle.wstring() + L"\"", out);
  const auto cleanup = [&tmp]() { std::error_code e; fs::remove(tmp, e); };  // our own temporary file
  if (code < 0 || code > 1) {
    cleanup();
    return L"mkvmerge failed (code {})"_format(code);
  }

  // Check the result before touching anything
  const auto after = ProbeFile(tmp);
  const auto new_size = fs::file_size(tmp, ec);
  if (!after.ok || !after.has_japanese || after.subtitle_tracks != before.subtitle_tracks + 1 ||
      std::abs(after.duration - before.duration) > 1.0 || new_size < item.size * 9 / 10) {
    cleanup();
    return L"the new file did not pass the check; nothing was changed";
  }

  const auto originals = item.video.parent_path() / L"Originals";
  fs::create_directories(originals, ec);
  entry.video = item.video;
  entry.backup = originals / item.video.filename();
  entry.subtitle = item.subtitle;
  entry.subtitle_backup = originals / item.subtitle.filename();
  if (fs::exists(entry.backup, ec) || fs::exists(entry.subtitle_backup, ec)) {
    cleanup();
    return L"Originals already holds a file with this name; nothing was changed";
  }
  if (!log.Add(entry)) {
    cleanup();
    return L"could not write the undo log; nothing was changed";
  }
  if (!::MoveFileExW(item.video.c_str(), entry.backup.c_str(), 0)) {
    log.DropLast();
    cleanup();
    return L"could not move the original aside";
  }
  if (!::MoveFileExW(tmp.c_str(), item.video.c_str(), 0)) {
    if (!::MoveFileExW(entry.backup.c_str(), item.video.c_str(), 0))  // keep the new file and the log entry
      return L"could not put the new file in place; the original is in \"Originals\"";
    log.DropLast();
    cleanup();
    return L"could not put the new file in place; the original is back";
  }
  if (!::MoveFileExW(item.subtitle.c_str(), entry.subtitle_backup.c_str(), 0)) {
    entry.subtitle_backup.clear();  // the external file stays (harmless duplicate)
    log.Update(entry);
  }
  return L"";
}

}  // namespace

void EmbedSubtitles(const std::vector<organize::LocalFile>& files, std::function<void()> on_finished) {
  const auto finish = [on_finished]() { if (on_finished) on_finished(); };
  const HWND owner = ui::DlgMain.GetWindowHandle();
  const wchar_t* title = L"Embed subtitles";

  if (!fs::exists(MkvmergeExe())) {
    ::MessageBox(owner, L"mkvtoolnix\\mkvmerge.exe was not found next to the program.", title, MB_OK | MB_ICONWARNING);
    return finish();
  }
  const auto items = std::make_shared<std::vector<Item>>(FindItems(files));
  const auto leftovers = DescribeLeftovers(FindLeftovers(files));
  if (items->empty()) {
    const std::wstring text = L"There are no .mkv files with a Japanese subtitle file (\"<video>.ja.ass\" or \".ja.srt\") next to them.\n" + leftovers;
    ::MessageBox(owner, text.c_str(), title, MB_OK | (leftovers.empty() ? MB_ICONINFORMATION : MB_ICONWARNING));
    return finish();
  }
  if (busy.exchange(true)) {
    ::MessageBox(owner, L"Another subtitle task is still running.", title, MB_OK | MB_ICONINFORMATION);
    return;
  }

  auto token = organize::OperationToken::TryAcquire(L"Embed subtitles");
  if (!token) {
    busy = false;
    ::MessageBox(owner, (L"Another operation is running (" + organize::OperationToken::Holder() + L"). Try again when it is done.").c_str(), title, MB_OK | MB_ICONINFORMATION);
    return finish();
  }
  uint64_t largest = 0;
  for (const auto& item : *items) largest = std::max(largest, item.size);
  std::wstring text = L"Embed the Japanese subtitle into {} video(s)?\n\n"_format(items->size());
  for (size_t i = 0; i < items->size() && i < 8; ++i) text += L"  " + (*items)[i].video.filename().wstring() + L"\n";
  if (items->size() > 8) text += L"  ... and {} more\n"_format(items->size() - 8);
  text += L"\nEach video is rewritten as a new file next to it (needs about {} MB free; this takes a "
          L"while on a network drive). The new file is checked, then swapped in. The old video and the "
          L"external subtitle are moved to an \"Originals\" folder, not deleted."_format(largest / (1024 * 1024) + 1);
  text += leftovers;
  if (::MessageBox(owner, text.c_str(), title, MB_YESNO | MB_ICONQUESTION) != IDYES) {
    busy = false;
    return finish();
  }

  auto work = [items, owner, title, finish, token = std::move(token)]() mutable {
    UndoLog log;
    auto entries = std::make_shared<std::vector<Entry>>();
    auto failures = std::make_shared<std::vector<std::wstring>>();
    for (size_t i = 0; i < items->size(); ++i) {
      const auto& item = (*items)[i];
      const auto name = item.video.filename().wstring();
      PostToUi([i, total = items->size(), name]() { ChangeStatusText(L"Embedding subtitle: {} of {} ({})"_format(i + 1, total, name)); SetTask(L"embed", L"Embedding subtitle {} of {}: {}"_format(i + 1, total, name), i, total); });
      Entry entry;
      const auto error = EmbedOne(item, entry, log);
      if (error.empty()) entries->push_back(entry);
      else failures->push_back(name + L": " + error);
    }
    PostToUi([entries, failures, owner, title, finish, logged = log.written()]() {
      ChangeStatusText(L"");
      EndTask(L"embed");
      std::wstring text = L"Embedded {} subtitle(s).\n"_format(entries->size());
      if (!entries->empty()) {
        text += L"Originals are in each folder's \"Originals\" folder";
        text += logged ? L"; an undo log is in data\\undo.\n" : L".\n";
      }
      if (!failures->empty()) {
        text += L"\nNot done ({}):\n"_format(failures->size());
        for (size_t i = 0; i < failures->size() && i < 8; ++i) text += L"  " + (*failures)[i] + L"\n";
      }
      busy = false;
      ::MessageBox(owner, text.c_str(), title, MB_OK | (failures->empty() ? MB_ICONINFORMATION : MB_ICONWARNING));
      finish();
    });
  };
  base::GuardedThread(std::move(work), [owner, title, finish](const std::string& what) {
    PostToUi([owner, title, finish, what = StrToWstr(what)]() {
      ChangeStatusText(L"");
      EndTask(L"embed");
      busy = false;
      const auto text = L"Embedding stopped: " + what +
                        L"\nFinished swaps are listed in data\\undo; originals are in the \"Originals\" folders.";
      ::MessageBox(owner, text.c_str(), title, MB_OK | MB_ICONWARNING);
      finish();
    });
  }).detach();
}

}  // namespace ui
