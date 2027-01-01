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

#include "ui/hato.h"

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <map>
#include <memory>
#include <regex>
#include <sstream>
#include <thread>

#include "base/file.h"
#include "base/format.h"
#include "base/gfx.h"
#include "base/json.h"
#include "base/string.h"
#include "organize/parse.h"
#include "organize/text.h"
#include "taiga/path.h"
#include "ui/dlg/dlg_input.h"
#include "ui/dlg/dlg_main.h"
#include "ui/tasks.h"
#include "ui/ui.h"

namespace ui {

namespace {

namespace fs = std::filesystem;

std::atomic<bool> busy{false};

constexpr DWORD kHatoIdleTimeout = 15 * 60 * 1000;        // no output for this long
constexpr DWORD kHatoTotalTimeout = 6 * 60 * 60 * 1000;   // a whole library can take hours

// Progress of a fetch in the shared task panel (see ui/tasks.h). Empty text ends it.
void Progress(const std::wstring& text, size_t done = 0, size_t total = 0) {
  ChangeStatusText(text);
  if (text.empty() || text == L"Hato: finished.") EndTask(L"hato");
  else SetTask(L"hato", text, done, total);
}

struct HatoRun {
  std::vector<std::wstring> videos;
  std::vector<std::wstring> folders;
  fs::path exe, root, work, list_file, config_file;  // work: our own data\hato (list file, per-run config)
  std::function<void()> on_finished;
};

struct Outcome {
  std::wstring name, outcome, skip, reason, output;
};

struct Summary {
  std::vector<Outcome> videos;
  std::wstring error;  // could not run, or text Hato printed on stderr
  int exit_code = 0;
  size_t Count(const std::wstring& outcome) const {
    size_t n = 0;
    for (const auto& v : videos)
      if (v.outcome == outcome) ++n;
    return n;
  }
};

std::wstring Utf8(const std::string& s) {
  if (s.empty()) return L"";
  const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(n, L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

std::wstring StringField(const Json& json, const char* key) {
  return json.contains(key) && json[key].is_string() ? Utf8(json[key].get<std::string>()) : L"";
}

fs::path ExeDirectory() {
  wchar_t buffer[MAX_PATH * 4];
  const DWORD n = ::GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
  return fs::path(std::wstring(buffer, n)).parent_path();
}

// Starts hato-cli with `arguments`, reads its output line by line.
// `on_line` gets every line of stdout (NDJSON from --json) as it arrives.
bool RunProcess(const HatoRun& run, const std::wstring& arguments,
                const std::function<void(const std::string&)>& on_line, Summary& summary) {
  // Hato keeps everything under our data folder, never in the user's profile
  ::SetEnvironmentVariableW(L"HATO_CACHE", run.root.c_str());
  ::SetEnvironmentVariableW(L"HATO_CONFIG", run.config_file.empty() ? nullptr : run.config_file.c_str());

  std::string pending;
  const int code = RunHidden(L"\"" + run.exe.wstring() + L"\" " + arguments, run.exe.parent_path().wstring(),
                             kHatoIdleTimeout, kHatoTotalTimeout, [&](const char* data, size_t size) {
    pending.append(data, size);
    for (size_t nl; (nl = pending.find('\n')) != std::string::npos;) {
      std::string line = pending.substr(0, nl);
      pending.erase(0, nl + 1);
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (!line.empty()) on_line(line);
    }
  });
  if (code == kRunNotStarted) {
    summary.error = L"Could not start hato-cli.exe.";
    return false;
  }
  if (code == kRunTimedOut) {
    summary.error = L"Hato stopped responding and was closed.";
    summary.exit_code = code;
    return false;
  }
  if (!pending.empty()) on_line(pending);
  summary.exit_code = code;
  return true;
}

Summary RunHato(const HatoRun& run, bool dry_run, bool progress_to_status) {
  Summary summary;
  std::wstring arguments;
  for (const auto& folder : run.folders)
    arguments += L"\"" + (folder.size() > 1 && folder.back() == L'\\' ? folder.substr(0, folder.size() - 1) : folder) + L"\" ";
  arguments += L"--only-list \"" + run.list_file.wstring() + L"\" --json --progress --archives --lang ja --candidates 8 --retry-now";
  if (dry_run) arguments += L" --dry-run";

  size_t done = 0;
  const size_t total = run.videos.size();
  std::string last_text;
  const auto on_line = [&](const std::string& line) {
    Json json;
    if (!JsonParseString(line, json) || !json.is_object() || !json.contains("type")) {
      last_text = line;  // plain text, e.g. an error message
      return;
    }
    const auto type = json["type"].get<std::string>();
    if (type == "video") {
      Outcome o{StringField(json, "name"), StringField(json, "outcome"), StringField(json, "skip"),
                StringField(json, "reason"), StringField(json, "output_path")};
      summary.videos.push_back(std::move(o));
    } else if (type == "progress" && json.contains("outcome")) {
      ++done;
      if (progress_to_status) {
        const auto text = L"Hato: {} of {} - {}"_format(done, total, StringField(json, "name"));
        PostToUi([text, done = done, total = total]() { Progress(text, done, total); });
      }
    }
  };
  if (!RunProcess(run, arguments, on_line, summary))
    return summary;
  if (summary.exit_code != 0 && summary.error.empty())
    summary.error = L"Hato stopped (exit code {}): {}"_format(summary.exit_code, Utf8(last_text));
  return summary;
}

std::wstring Describe(const Summary& s, bool dry_run) {
  std::wstring text;
  if (dry_run) {
    text += L"Hato can fetch {} of {} video(s).\n"_format(s.Count(L"PLANNED"), s.videos.size());
  } else {
    text += L"Fetched {} of {} video(s).\n"_format(s.Count(L"CONFIDENT"), s.videos.size());
    text += L"Refused: {}, errors: {}.\n"_format(s.Count(L"REFUSED"), s.Count(L"ERROR"));
  }
  text += L"Not on jimaku.cc: {}, skipped (already has subtitles etc.): {}.\n"_format(
      s.Count(L"NOT_FOUND"), s.Count(L"SKIPPED"));

  int listed = 0;
  for (const auto& v : s.videos) {
    const bool good = v.outcome == L"PLANNED" || v.outcome == L"CONFIDENT";
    if (good || listed >= 8) continue;
    auto reason = v.reason;
    if (reason.size() > 110) reason = reason.substr(0, 107) + L"...";
    text += L"\n- " + v.name + L": " + v.outcome + (reason.empty() ? L"" : L" (" + reason + L")");
    ++listed;
  }
  if (!s.error.empty()) text += L"\n\n" + s.error;
  return text;
}

}  // namespace

int RunHidden(const std::wstring& command_line, const std::wstring& working_directory,
              DWORD idle_timeout_ms, DWORD total_timeout_ms,
              const std::function<void(const char*, size_t)>& on_data) {
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE read_pipe = nullptr, write_pipe = nullptr;
  if (!::CreatePipe(&read_pipe, &write_pipe, &sa, 0))
    return kRunNotStarted;
  ::SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);
  const HANDLE nul = ::CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

  // Name the handles the child gets, so helpers started at the same time don't hold each other's pipes
  HANDLE inherited[2] = {write_pipe, nul};
  const DWORD inherited_count = nul != INVALID_HANDLE_VALUE ? 2 : 1;
  SIZE_T attribute_size = 0;
  ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
  std::vector<char> attribute_buffer(attribute_size);
  auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_buffer.data());
  const bool initialized = ::InitializeProcThreadAttributeList(attributes, 1, 0, &attribute_size) != FALSE;

  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
  si.StartupInfo.wShowWindow = SW_HIDE;
  si.StartupInfo.hStdOutput = write_pipe;
  si.StartupInfo.hStdError = write_pipe;
  si.StartupInfo.hStdInput = nul != INVALID_HANDLE_VALUE ? nul : nullptr;
  si.lpAttributeList = attributes;
  PROCESS_INFORMATION pi{};
  std::wstring command = command_line;
  const BOOL started =
      initialized &&
      ::UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited,
                                  inherited_count * sizeof(HANDLE), nullptr, nullptr) &&
      ::CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                       CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                       working_directory.c_str(), &si.StartupInfo, &pi);
  if (initialized) ::DeleteProcThreadAttributeList(attributes);
  ::CloseHandle(write_pipe);
  if (nul != INVALID_HANDLE_VALUE) ::CloseHandle(nul);
  if (!started) {
    ::CloseHandle(read_pipe);
    return kRunNotStarted;
  }
  const HANDLE job = ::CreateJobObjectW(nullptr, nullptr);
  const bool in_job = job && ::AssignProcessToJobObject(job, pi.hProcess);
  ::ResumeThread(pi.hThread);

  // Poll: a blocking read could wait forever (a hung child, or a grandchild holding the pipe open)
  const ULONGLONG start = ::GetTickCount64();
  ULONGLONG last_output = start;
  bool timed_out = false;
  char buffer[8192];
  for (;;) {
    const bool exited = ::WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0;
    DWORD available = 0;
    const bool open = ::PeekNamedPipe(read_pipe, nullptr, 0, nullptr, &available, nullptr) != FALSE;
    if (open && available) {
      DWORD read = 0;
      if (!::ReadFile(read_pipe, buffer, sizeof(buffer), &read, nullptr) || !read) break;
      last_output = ::GetTickCount64();
      on_data(buffer, read);
    } else if (exited) {
      break;
    }
    const ULONGLONG now = ::GetTickCount64();
    if (now - last_output > idle_timeout_ms || now - start > total_timeout_ms) {
      timed_out = true;
      break;
    }
    if (!open || !available) ::Sleep(30);
  }

  if (timed_out) {
    if (in_job) ::TerminateJobObject(job, 1);
    else ::TerminateProcess(pi.hProcess, 1);
    ::WaitForSingleObject(pi.hProcess, 10000);
  }
  DWORD code = 1;
  ::GetExitCodeProcess(pi.hProcess, &code);
  if (job) ::CloseHandle(job);
  ::CloseHandle(pi.hThread);
  ::CloseHandle(pi.hProcess);
  ::CloseHandle(read_pipe);
  return timed_out ? kRunTimedOut : static_cast<int>(code);
}

void PostToUi(std::function<void()> function) {
  auto* heap = new std::function<void()>(std::move(function));
  if (!::PostMessage(DlgMain.GetWindowHandle(), WM_TAIGA_RUNONUI, 0, reinterpret_cast<LPARAM>(heap)))
    delete heap;
}

namespace {
std::wstring GroupsFile() { return taiga::GetPath(taiga::Path::Data) + L"subtitle_groups.json"; }
}  // namespace

std::vector<std::wstring> GetSubtitleGroups(int anime_id) {
  std::string content;
  Json json;
  std::vector<std::wstring> groups;
  if (!ReadFromFile(GroupsFile(), content) || !JsonParseString(content, json) || !json.is_object())
    return groups;
  const auto key = std::to_string(anime_id);
  if (json.contains(key) && json[key].is_array())
    for (const auto& g : json[key])
      if (g.is_string()) groups.push_back(Utf8(g.get<std::string>()));
  return groups;
}

std::vector<std::wstring> GetExcludedGroups() {
  std::string content;
  Json json;
  if (ReadFromFile(GroupsFile(), content) && JsonParseString(content, json) && json.is_object() &&
      json.contains("!") && json["!"].is_array()) {
    std::vector<std::wstring> groups;
    for (const auto& g : json["!"])
      if (g.is_string()) groups.push_back(Utf8(g.get<std::string>()));
    return groups;
  }
  return {L"Nekomoe kissaten&LoliHouse"};  // the default blanket exclusion
}

void SetExcludedGroups(const std::vector<std::wstring>& groups) {
  std::string content;
  Json json = Json::object();
  if (ReadFromFile(GroupsFile(), content)) {
    Json existing;
    if (JsonParseString(content, existing) && existing.is_object()) json = existing;
  }
  json["!"] = Json::array();
  for (const auto& g : groups) json["!"].push_back(WstrToStr(g));
  SaveToFile(json.dump(1), GroupsFile());
}

void SetSubtitleGroups(int anime_id, const std::vector<std::wstring>& groups) {
  std::string content;
  Json json = Json::object();
  if (ReadFromFile(GroupsFile(), content)) {
    Json existing;
    if (JsonParseString(content, existing) && existing.is_object()) json = existing;
  }
  const auto key = std::to_string(anime_id);
  if (groups.empty()) {
    json.erase(key);
  } else {
    json[key] = Json::array();
    for (const auto& g : groups) json[key].push_back(WstrToStr(g));
  }
  SaveToFile(json.dump(1), GroupsFile());
}

namespace {

// Subtitle release groups offered on jimaku.cc for the show of `video`, most
// files first: Hato identifies the entry, then lists its files.
struct JimakuInfo {
  long long entry = 0;
  std::vector<std::wstring> files;                    // every file name on the entry
  std::vector<std::pair<std::wstring, int>> groups;   // release group, file count
};

std::wstring GroupOf(const std::wstring& file_name) {
  if (file_name.empty() || file_name[0] != L'[') return L"";
  const auto close = file_name.find(L']');
  return close == std::wstring::npos || close < 2 ? L"" : file_name.substr(1, close - 1);
}

JimakuInfo ListJimakuGroups(const HatoRun& run, const std::wstring& video) {
  JimakuInfo info;
  auto& groups = info.groups;
  Summary scratch;
  const auto collect = [](std::string& out) {
    return [&out](const std::string& line) { out += line; };
  };

  std::string identified;
  const auto name = fs::path(video).filename().wstring();
  if (!RunProcess(run, L"identify --json \"" + name + L"\"", collect(identified), scratch))
    return info;
  Json json;
  if (!JsonParseString(identified, json) || !json.is_object())
    return info;
  long long entry = 0;
  // A show Hato already knows comes back from its cache: "resolved", no candidates
  if (json.contains("resolved") && json["resolved"].is_object() && json["resolved"].contains("entry_id") &&
      json["resolved"]["entry_id"].is_number_integer())
    entry = json["resolved"]["entry_id"].get<long long>();
  if (!entry && json.contains("candidates") && json["candidates"].is_array())
    for (const auto& c : json["candidates"])
      if (c.value("accepted", false) && c.contains("id")) { entry = c["id"].get<long long>(); break; }
  if (!entry) return info;
  info.entry = entry;

  std::string listing;
  if (!RunProcess(run, L"files --json " + std::to_wstring(entry), collect(listing), scratch))
    return info;
  Json files;
  if (!JsonParseString(listing, files) || !files.is_array())
    return info;

  std::map<std::wstring, int> counts;
  for (const auto& f : files) {
    if (!f.contains("name") || !f["name"].is_string()) continue;
    const auto file_name = Utf8(f["name"].get<std::string>());
    info.files.push_back(file_name);
    const auto group = GroupOf(file_name);
    if (!group.empty()) ++counts[group];
  }
  for (const auto& [group, count] : counts) groups.push_back({group, count});
  std::sort(groups.begin(), groups.end(), [](const auto& a, const auto& b) {
    return a.second != b.second ? a.second > b.second : a.first < b.first;
  });
  return info;
}

// --- "Use this source": pair each video with one file of one release group ---

constexpr double kAcceptRate = 0.45;  // about twice what chance gives; the user's call

// Episode number of a subtitle file name, or -1 (unknown, or a batch of several episodes)
int SubtitleEpisode(const std::wstring& name) {
  static const std::wregex range(L"(\\d+)\\s*-\\s*(\\d+)\\s*[\\(\\[.]");
  static const std::wregex kanji(L"\u7b2c\\s*(\\d+)\\s*\u8a71");
  static const std::wregex dashed(L" - (\\d+)(?:v\\d)?[ .\\(\\[]");
  std::wsmatch m;
  if (std::regex_search(name, m, kanji)) return std::stoi(m[1]);
  if (std::regex_search(name, m, range) && std::stoi(m[1]) != std::stoi(m[2]) &&
      std::stoi(m[1]) < std::stoi(m[2]) && std::stoi(m[2]) < 1000)
    return -1;
  if (std::regex_search(name, m, dashed)) return std::stoi(m[1]);
  return -1;
}

struct PairResult {
  std::wstring video, file, group, outcome, reason;
  double rate = 0;
  bool written = false;
  std::wstring output;
};

std::wstring PickFile(const JimakuInfo& info, const std::wstring& group, int episode) {
  std::wstring best;
  int best_rank = 99;
  for (const auto& name : info.files) {
    if (GroupOf(name) != group || SubtitleEpisode(name) != episode) continue;
    const auto ext = organize::ToLowerAscii(fs::path(name).extension().wstring());
    int rank = ext == L".ass" ? 0 : ext == L".ssa" ? 1 : ext == L".srt" ? 2 : 99;
    if (rank == 99) continue;
    // other languages / variants come last
    for (const wchar_t* tag : {L"CHS", L"CHT", L"CHI", L"ENG"})
      if (name.find(tag) != std::wstring::npos) rank += 10;
    if (rank < best_rank || (rank == best_rank && name.size() < best.size())) {
      best = name;
      best_rank = rank;
    }
  }
  return best;
}

// Japanese subtitle files already beside `video`: they are moved to "Originals" before `sync --force`
// writes, so nothing the user had is overwritten. Returns (where it was, where it is now).
using Moved = std::vector<std::pair<fs::path, fs::path>>;

bool SetAsideSubtitles(const fs::path& video, Moved& moved) {
  const auto originals = video.parent_path() / L"Originals";
  std::error_code ec;
  for (const wchar_t* ext : {L".ja.ass", L".ja.ssa", L".ja.srt", L".ja.vtt"}) {
    const auto file = video.parent_path() / (video.stem().wstring() + ext);
    if (!fs::exists(file, ec)) continue;
    fs::create_directories(originals, ec);
    auto target = originals / file.filename();
    for (int i = 2; fs::exists(target, ec) && i < 1000; ++i)
      target = originals / (video.stem().wstring() + L" (" + std::to_wstring(i) + L")" + ext);
    if (!::MoveFileExW(file.c_str(), target.c_str(), 0)) return false;
    moved.push_back({file, target});
  }
  return true;
}

// Puts them back where nothing new was written in their place (never overwrites)
void RestoreSubtitles(const Moved& moved) {
  for (const auto& [was, is] : moved) ::MoveFileExW(is.c_str(), was.c_str(), 0);
}

// Measures (or writes) one pair with `hato sync`
PairResult SyncPair(const HatoRun& run, long long entry, const std::wstring& file, const std::wstring& video,
                    bool write) {
  PairResult r;
  r.video = video;
  r.file = file;
  std::string out;
  Summary scratch;
  std::wstring arguments = L"sync --json " + std::wstring(write ? L"--force " : L"--dry-run ") + L"--fetch " +
                           std::to_wstring(entry) + L" \"" + file + L"\" \"" + video + L"\"";
  Moved moved;
  if (write && !SetAsideSubtitles(video, moved)) {
    RestoreSubtitles(moved);
    r.outcome = L"ERROR";
    r.reason = L"could not set the existing subtitle aside; not written";
    return r;
  }
  struct Restore {  // on every way out, unless the new file was written
    const Moved& moved;
    bool keep = false;
    ~Restore() { if (!keep) RestoreSubtitles(moved); }
  } restore{moved};
  if (!RunProcess(run, arguments, [&out](const std::string& line) { out = line; }, scratch)) {
    r.outcome = L"ERROR";
    r.reason = scratch.error;
    return r;
  }
  Json json;
  if (!JsonParseString(out, json) || !json.is_object()) {
    r.outcome = L"ERROR";
    r.reason = Utf8(out);
    return r;
  }
  r.outcome = StringField(json, "outcome");
  r.reason = StringField(json, "reason");
  r.output = StringField(json, "output_path");
  if (json.contains("match_rate") && json["match_rate"].is_number()) r.rate = json["match_rate"].get<double>();
  r.written = json.contains("written") && json["written"].is_boolean() && json["written"].get<bool>();
  restore.keep = r.written;
  return r;
}

// `groups` are tried in order for every video (at most 4); the first whose file
// reaches the accept rate wins, otherwise the best measured one is shown.
// An unattended run (auto-organize) answers every question itself and shows no message boxes.
std::atomic<bool> g_unattended{false};

// A worker thread must not let an exception escape: that ends the whole program. On any error the run
// stops, the busy flag is released and the user is told.
template <class F>
std::thread GuardedThread(F work) {
  return std::thread([work]() mutable {
    std::wstring what = L"unexpected error";
    try {
      work();
      return;
    } catch (const std::exception& e) {
      what = Utf8(e.what());
    } catch (...) {
    }
    PostToUi([what]() {
      Progress(L"Hato stopped: " + what);
      busy = false;
      g_unattended = false;
    });
  });
}

int Ask(HWND owner, const std::wstring& text, const wchar_t* title) {
  return g_unattended ? IDYES : ::MessageBox(owner, text.c_str(), title, MB_YESNO | MB_ICONQUESTION);
}

void Tell(HWND owner, const std::wstring& text, const wchar_t* title, UINT icon = MB_ICONINFORMATION) {
  if (!g_unattended) ::MessageBox(owner, text.c_str(), title, MB_OK | icon);
}

void RunSourcePairs(std::shared_ptr<HatoRun> run, std::shared_ptr<JimakuInfo> info, std::vector<std::wstring> groups,
                    std::vector<std::wstring> videos, HWND owner, const wchar_t* title, std::function<void()> done) {
  const auto group = Join(groups, L", ");
  Progress(L"Hato: measuring {} episode(s) against {}..."_format(videos.size(), group));
  GuardedThread([run, info, groups, group, videos, owner, title, done]() {
    auto results = std::make_shared<std::vector<PairResult>>();
    size_t index = 0;
    for (const auto& video : videos) {
      ++index;
      const auto name = fs::path(video).filename().wstring();
      const auto fields = organize::ParseRaw(name);
      int episode = -1;
      if (!fields.episodes.empty()) try { episode = std::stoi(fields.episodes.front()); } catch (...) {}
      PairResult r;
      r.video = video;
      r.outcome = L"NO FILE";
      r.reason = L"no file from these groups for this episode";
      int tried = 0;
      for (const auto& g : groups) {
        const auto file = episode >= 0 ? PickFile(*info, g, episode) : L"";
        if (file.empty()) continue;
        if (++tried > 4) break;
        auto candidate = SyncPair(*run, info->entry, file, video, false);
        candidate.group = g;
        const bool better = r.outcome == L"NO FILE" || r.outcome == L"ERROR" || candidate.rate > r.rate;
        if (better) r = candidate;
        if (r.outcome == L"CONFIDENT" || r.rate >= kAcceptRate) break;
      }
      results->push_back(r);
      PostToUi([index, total = videos.size(), name]() { Progress(L"Measured {} of {} ({})"_format(index, total, name), index, total); });
    }

    PostToUi([run, info, group, results, owner, title, done]() {
      Progress(L"");
      std::wstring text = L"Sources tried: " + group + L"\n\n";
      std::vector<const PairResult*> accepted;
      for (const auto& r : *results) {
        const auto name = fs::path(r.video).filename().wstring();
        if (r.outcome == L"NO FILE" || r.outcome == L"ERROR") {
          text += name + L": " + r.reason.substr(0, 60) + L"\n";
        } else {
          const bool ok = r.outcome == L"CONFIDENT" || r.rate >= kAcceptRate;
          text += name + L": {}%  {} [{}]\n"_format(static_cast<int>(r.rate * 100 + 0.5), ok ? L"accepted" : L"too low", r.group);
          if (ok) accepted.push_back(&r);
        }
      }
      if (accepted.empty()) {
        text += L"\nNothing reached {}%.\n"_format(static_cast<int>(kAcceptRate * 100));
        Tell(owner, text, title);
        return done();
      }
      text += L"\nWrite {} subtitle(s) next to the videos (as .ja files)? Matches of {}% or more are accepted.\n"
              L"Any .ja subtitle already there is moved to the folder's \"Originals\" first.\n"
              L"Play one to check the sync."_format(accepted.size(), static_cast<int>(kAcceptRate * 100));
      if (Ask(owner, text, title) != IDYES)
        return done();

      std::vector<PairResult> todo;
      for (const auto* r : accepted) todo.push_back(*r);
      GuardedThread([run, info, todo, owner, title, done]() {  // (group is already part of each pair)
        int written = 0;
        std::wstring problems;
        size_t n = 0;
        for (const auto& pair : todo) {
          PostToUi([n, total = todo.size(), name = fs::path(pair.video).filename().wstring()]() { Progress(L"Writing subtitle {} of {} ({})"_format(n + 1, total, name), n, total); });
          ++n;
          const auto r = SyncPair(*run, info->entry, pair.file, pair.video, true);
          if (r.written) ++written;
          else problems += fs::path(pair.video).filename().wstring() + L": " + r.reason.substr(0, 70) + L"\n";
        }
        PostToUi([written, total = todo.size(), problems, owner, title, done]() {
          Progress(L"Hato: finished.");
          std::wstring text = L"Wrote {} of {} subtitle(s).\n"_format(written, total);
          if (!problems.empty()) text += L"\n" + problems;
          Tell(owner, text, title);
          done();
        });
      }).detach();
    });
  }).detach();
}

// Writes the per-run config, the video list, and starts the plan.
void StartRun(std::shared_ptr<HatoRun> run, std::vector<std::wstring> videos,
              std::vector<std::wstring> preferred_groups, HWND owner, const wchar_t* title,
              std::function<void()> done) {
  std::error_code ec;
  const bool shared = true;  // the per-run config is built from our config.toml
  // Hato should not update itself behind our back. A run with preferred
  // subtitle groups gets its own config file naming them.
  if (!fs::exists(run->root / L"config.toml", ec)) {
    std::string config = "auto_update = false\n";
    SaveToFile(config, (run->root / L"config.toml").wstring());
  }
  run->config_file.clear();
  if (!preferred_groups.empty()) {
    // The user's own settings (when sharing their Hato) with our group list on top
    std::string base = shared ? "" : "auto_update = false\n";
    if (shared) {
      std::string theirs;
      ReadFromFile((run->root / L"config.toml").wstring(), theirs);
      std::string kept;
      bool skipping = false;
      size_t pos = 0;
      while (pos < theirs.size()) {
        size_t end = theirs.find('\n', pos);
        const std::string line = theirs.substr(pos, end == std::string::npos ? std::string::npos : end - pos + 1);
        pos = end == std::string::npos ? theirs.size() : end + 1;
        if (!skipping && line.rfind("favourite_groups", 0) == 0) {
          skipping = line.find(']') == std::string::npos;  // a list spread over several lines
          continue;
        }
        if (skipping) {
          if (line.find(']') != std::string::npos) skipping = false;
          continue;
        }
        kept += line;
      }
      base = kept;
    }
    std::string config = "favourite_groups = [";
    bool first = true;
    for (auto group : preferred_groups) {
      group.erase(std::remove_if(group.begin(), group.end(),
                                 [](wchar_t c) { return c == L'"' || c == L'\\' || c == L'\n'; }),
                  group.end());
      if (group.empty()) continue;
      config += (first ? "\"" : ", \"") + WstrToStr(group) + "\"";
      first = false;
    }
    config += "]\n" + base;
    run->config_file = run->work / L"run-config.toml";
    SaveToFile(config, run->config_file.wstring());
  }

  // One video path per line (UTF-8), folders = the folders those videos are in
  std::string list;
  std::vector<std::wstring> folders;
  for (const auto& video : videos) {
    list += WstrToStr(video) + "\n";
    const auto folder = fs::path(video).parent_path().wstring();
    if (std::find(folders.begin(), folders.end(), folder) == folders.end())
      folders.push_back(folder);
  }
  run->folders = folders;
  run->list_file = run->work / L"only-list.txt";
  SaveToFile(list, run->list_file.wstring());

  Progress(L"Hato: planning {} video(s)..."_format(videos.size()));

  GuardedThread([run, owner, title, done]() {
    auto plan = std::make_shared<Summary>(RunHato(*run, true, true));
    PostToUi([run, plan, owner, title, done]() {
      Progress(L"");
      const auto planned = plan->Count(L"PLANNED");
      if (!plan->error.empty() || planned == 0) {
        Tell(owner, Describe(*plan, true), title);
        return done();
      }
      const auto question = Describe(*plan, true) + L"\n\nDownload them now? Subtitles are saved next to the videos as .ja files.";
      if (Ask(owner, question, title) != IDYES)
        return done();

      GuardedThread([run, owner, title, done]() {
        auto result = std::make_shared<Summary>(RunHato(*run, false, true));
        PostToUi([result, owner, title, done]() {
          Progress(L"Hato: finished.");
          Tell(owner, Describe(*result, false), title);
          done();
        });
      }).detach();
    });
  }).detach();
}

}  // namespace

// The videos of one show folder: look up the jimaku.cc groups, pick the source and fetch.
void FetchFolder(std::shared_ptr<HatoRun> run, std::vector<std::wstring> videos, std::vector<std::wstring> default_groups,
                 HWND owner, const wchar_t* title, std::function<void()> done) {
  Progress(L"Hato: looking up the subtitle groups on jimaku.cc...");
  GuardedThread([run, videos, default_groups, owner, title, done]() {
    auto info = std::make_shared<JimakuInfo>(ListJimakuGroups(*run, videos.front()));
    PostToUi([run, videos, default_groups, info, owner, title, done]() {
      const auto excluded = GetExcludedGroups();
      const auto is_excluded = [&excluded](const std::wstring& g) {
        return std::any_of(excluded.begin(), excluded.end(), [&g](const std::wstring& e) { return organize::ToLowerAscii(e) == organize::ToLowerAscii(g); });
      };
      std::vector<std::pair<std::wstring, int>> groups;
      bool excluded_present = false;
      for (const auto& g : info->groups) {
        if (is_excluded(g.first)) excluded_present = true;
        else groups.push_back(g);
      }
      Progress(L"");
      if (groups.empty() && !excluded_present)
        return StartRun(run, videos, default_groups, owner, title, done);

      // Pick the group whose subtitles are tried first
      enum : UINT { kSkip = 1, kSetDefault = 2, kExcluded = 3, kGroupBase = 10 };
      HMENU menu = ::CreatePopupMenu();
      const std::wstring skip_label =
          L"Skip selection (" + (default_groups.empty() ? std::wstring(L"your Hato settings") : Join(default_groups, L", ")) + L")";
      ::AppendMenu(menu, MF_STRING, kSkip, skip_label.c_str());
      ::AppendMenu(menu, MF_SEPARATOR, 0, nullptr);
      ::AppendMenu(menu, MF_STRING | MF_GRAYED, 0, L"Use this source (measures each episode against it):");
      for (size_t i = 0; i < groups.size(); ++i) {
        std::wstring label = groups[i].first;
        for (size_t pos = 0; (pos = label.find(L'&', pos)) != std::wstring::npos; pos += 2) label.insert(pos, 1, L'&');
        label += L"   (" + std::to_wstring(groups[i].second) + L" files)";
        ::AppendMenu(menu, MF_STRING, kGroupBase + static_cast<UINT>(i), label.c_str());
      }
      ::AppendMenu(menu, MF_SEPARATOR, 0, nullptr);
      ::AppendMenu(menu, MF_STRING, kSetDefault, L"Set global default group...");
      ::AppendMenu(menu, MF_STRING, kExcluded, L"Excluded groups...");
      POINT cursor;
      ::GetCursorPos(&cursor);
      if (!g_unattended) ::SetForegroundWindow(owner);
      UINT choice = g_unattended ? kSkip : ::TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, cursor.x, cursor.y, 0, owner, nullptr);
      ::DestroyMenu(menu);

      auto chosen = default_groups;
      if (choice == 0)
        return done();  // menu dismissed: cancel
      // Skip selection: Hato picks, unless an excluded group is on this show -
      // Hato cannot exclude a group, so the remaining sources are measured instead
      const auto skip_with_exclusions = [&]() {
        std::vector<std::wstring> order;
        for (const auto& g : default_groups)
          if (std::any_of(groups.begin(), groups.end(), [&g](const auto& x) { return x.first == g; })) order.push_back(g);
        for (const auto& g : groups)
          if (std::find(order.begin(), order.end(), g.first) == order.end()) order.push_back(g.first);
        return order;
      };
      if (choice == kExcluded) {
        InputDialog dlg;
        dlg.title = L"Excluded subtitle groups";
        dlg.info = L"Groups that are never used (separate with commas):";
        dlg.text = Join(excluded, L", ");
        dlg.Show(owner);
        if (dlg.result != IDOK)
          return done();
        std::vector<std::wstring> parsed;
        std::wstringstream stream(dlg.text);
        for (std::wstring part; std::getline(stream, part, L',');) {
          Trim(part);
          if (!part.empty()) parsed.push_back(part);
        }
        SetExcludedGroups(parsed);
        ::MessageBox(owner, L"Saved. Press Fetch JA subs... again to use it.", title, MB_OK | MB_ICONINFORMATION);
        return done();
      }
      if (choice == kSkip && excluded_present)
        return RunSourcePairs(run, info, skip_with_exclusions(), videos, owner, title, done);
      if (choice == kSetDefault) {
        InputDialog dlg;
        dlg.title = L"Global default subtitle group";
        dlg.info = L"Subtitle release groups to try first when none is chosen (separate with commas):";
        dlg.text = Join(GetSubtitleGroups(0), L", ");
        dlg.Show(owner);
        if (dlg.result != IDOK)
          return done();
        std::vector<std::wstring> parsed;
        std::wstringstream stream(dlg.text);
        for (std::wstring part; std::getline(stream, part, L',');) {
          Trim(part);
          if (!part.empty()) parsed.push_back(part);
        }
        SetSubtitleGroups(0, parsed);
        chosen = parsed;
      } else if (choice >= kGroupBase) {
        return RunSourcePairs(run, info, {groups[choice - kGroupBase].first}, videos, owner, title, done);
      }
      StartRun(run, videos, chosen, owner, title, done);
    });
  }).detach();
}

void FetchJapaneseSubtitles(const std::vector<std::wstring>& videos, std::function<void()> on_finished,
                            const std::vector<std::wstring>& preferred_groups, bool unattended) {
  const HWND owner = DlgMain.GetWindowHandle();
  const wchar_t* title = L"Japanese subtitles";
  if (busy.exchange(true)) {
    if (!unattended) ::MessageBox(owner, L"Hato is already running.", title, MB_OK | MB_ICONINFORMATION);
    return;
  }
  g_unattended = unattended;
  const auto done = [on_finished]() {
    busy = false;
    g_unattended = false;
    if (on_finished) on_finished();
  };

  auto run = std::make_shared<HatoRun>();
  run->exe = ExeDirectory() / L"hato" / L"hato-cli.exe";
  run->root = fs::path(taiga::GetPath(taiga::Path::Data)) / L"hato";
  run->on_finished = on_finished;
  run->videos = videos;

  std::error_code ec;
  if (!fs::exists(run->exe, ec)) {
    Tell(owner, L"The Hato helper was not found:\n" + run->exe.wstring(), title, MB_ICONWARNING);
    return done();
  }
  if (videos.empty()) {
    Tell(owner, L"There is nothing to fetch.", title);
    return done();
  }

  // Hato's key, settings and history live in anontokyo's own data\hato
  run->work = run->root;
  fs::create_directories(run->root, ec);
  const bool shared = true;  // the per-run config below is built from our config.toml
  const bool has_key = [&]() {
    if (::GetEnvironmentVariableW(L"HATO_JIMAKU_KEY", nullptr, 0) > 0) return true;
    std::error_code e2;
    return fs::exists(run->root / L"key.txt", e2) && fs::file_size(run->root / L"key.txt", e2) > 0;
  }();
  if (!has_key && unattended) return done();  // never ask a question nobody is there to answer
  if (!has_key) {
    // Ask for the key right here and keep it in data\hato\key.txt
    InputDialog dlg;
    dlg.title = L"jimaku.cc API key";
    dlg.info = L"Enter your jimaku.cc API key (from your jimaku.cc account page):";
    dlg.SetPassword(true);
    dlg.Show(owner);
    auto key = dlg.text;
    Trim(key);
    if (dlg.result != IDOK || key.empty())
      return done();
    if (!SaveToFile(WstrToStr(key), (run->root / L"key.txt").wstring())) {
      ::MessageBox(owner, L"Could not save the key.", title, MB_OK | MB_ICONWARNING);
      return done();
    }
  }
  // Global default group (used when the anime has none, and for "skip selection")
  std::vector<std::wstring> default_groups = !preferred_groups.empty() ? preferred_groups : GetSubtitleGroups(0);

  // The picker needs one show; with several folders just use the default
  bool one_folder = true;
  for (const auto& video : videos)
    if (fs::path(video).parent_path() != fs::path(videos.front()).parent_path()) one_folder = false;
  if (!one_folder && unattended) {
    // One show folder after another, each with its own source lookup
    auto queue = std::make_shared<std::vector<std::vector<std::wstring>>>();
    for (const auto& video : videos) {
      const auto folder = fs::path(video).parent_path();
      if (queue->empty() || fs::path(queue->back().front()).parent_path() != folder) {
        bool found = false;
        for (auto& group : *queue)
          if (fs::path(group.front()).parent_path() == folder) { group.push_back(video); found = true; break; }
        if (found) continue;
        queue->push_back({});
      }
      queue->back().push_back(video);
    }
    auto step = std::make_shared<std::function<void(size_t)>>();
    *step = [=](size_t index) {
      if (index >= queue->size()) return done();
      auto next_run = std::make_shared<HatoRun>(*run);
      next_run->videos = (*queue)[index];
      FetchFolder(next_run, (*queue)[index], default_groups, owner, title, [step, index]() { (*step)(index + 1); });
    };
    return (*step)(0);
  }
  if (!one_folder)
    return StartRun(run, videos, default_groups, owner, title, done);

  return FetchFolder(run, videos, default_groups, owner, title, done);
}

}  // namespace ui
