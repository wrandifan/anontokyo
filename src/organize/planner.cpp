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

#include "organize/planner.h"
#include "organize/deluge.h"

#include <algorithm>
#include <cwctype>
#include <atomic>
#include <chrono>
#include <regex>
#include <set>
#include <sstream>
#include <tuple>

#include <windows.h>

#include "organize/internal.h"
#include "organize/parse.h"
#include "organize/text.h"

namespace organize {

using namespace detail;

std::set<std::wstring> Options::DefaultSkipFolders() {
  return {L"1314173", L"670738",
          L"Summer Pockets -\u30B5\u30DE\u30FC\u30DD\u30B1\u30C3\u30C4- \u521D\u56DE\u9650\u5B9A\u7248 + \u7279\u5178",
          L"[220930] [Key] \u7D42\u306E\u30B9\u30C6\u30E9 \u521D\u56DE\u9650\u5B9A\u7248 + Original Soundtrack",
          L"[261218] [Key] Summer Pockets Sunnyside Stories"};
}

namespace detail {

std::wstring Capitalize(const std::wstring& s) {
  std::wstring out = s;
  for (size_t i = 0; i < out.size(); ++i)
    out[i] = static_cast<wchar_t>(i == 0 ? std::towupper(out[i]) : std::towlower(out[i]));
  return out;
}

bool IsSeasonName(const std::wstring& s) {
  return s == L"Winter" || s == L"Spring" || s == L"Summer" || s == L"Fall";
}

bool IsYearName(const std::wstring& s) {
  return s.size() == 4 && std::all_of(s.begin(), s.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
}

std::wstring Num2(int n) {
  auto s = std::to_wstring(n);
  if (s.size() < 2) s.insert(0, 2 - s.size(), L'0');
  return s;
}

std::wstring Percent(double score) {
  wchar_t buffer[32];
  swprintf(buffer, 32, L"%.0f%%", score * 100.0);
  return buffer;
}

std::wstring RelPath(const fs::path& path, const fs::path& base) {
  return path.lexically_relative(base).wstring();
}

std::wstring Key(const fs::path& p) { return PathKey(p); }

}  // namespace detail

// Says in the plan's log that files still being downloaded were left alone.
void NoteInProgress(Plan& plan) {
  NoteListErrors(plan.findings, plan.console);
  const auto skipped = TakeInProgressFiles();
  if (const auto problem = DelugeLastError(); !problem.empty()) {
    const auto note = L"Deluge could not be checked (" + problem + L"); only the file-age checks were used";
    plan.console.push_back(note);
    plan.log.push_back(note);
  }
  if (skipped.empty()) return;
  plan.counts["downloading"] = static_cast<int>(skipped.size());
  const auto line = std::to_wstring(skipped.size()) + L" file(s) are still being downloaded and were left alone: " + skipped.front() +
                    (skipped.size() > 1 ? L", ..." : L"");
  plan.console.push_back(line);
  plan.log.push_back(line);
}

namespace detail {

}  // namespace detail

namespace {

std::atomic<int> g_download_idle_seconds{0};
thread_local std::vector<std::wstring> t_in_progress;  // names ListDir kept back on this thread
thread_local std::set<std::wstring> t_list_errors;     // folders ListDir could not read

// Is another program writing to this file right now? (it cannot be opened while denying writers)
bool IsOpenForWriting(const fs::path& file) {
  HANDLE handle = ::CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return ::GetLastError() == ERROR_SHARING_VIOLATION;
  ::CloseHandle(handle);
  return false;
}

}  // namespace

void SetDownloadGuard(int idle_seconds) { g_download_idle_seconds = idle_seconds < 0 ? 0 : idle_seconds; }

std::vector<std::wstring> TakeInProgressFiles() {
  auto out = std::move(t_in_progress);
  t_in_progress.clear();
  return out;
}

namespace detail {

std::vector<fs::directory_entry> ListDir(const fs::path& dir) {
  std::vector<fs::directory_entry> out;
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code link_ec;
    const auto type = it->symlink_status(link_ec).type();  // cached by the listing, no extra lookup
    if (type == fs::file_type::symlink || type == fs::file_type::junction) continue;
    out.push_back(*it);
  }
  if (ec && ec != std::errc::no_such_file_or_directory) {  // half a listing is worse than none
    t_list_errors.insert(dir.wstring());
    return {};
  }

  const int idle = g_download_idle_seconds.load();
  if (idle <= 0 && !DelugeEnabled()) return out;

  // Keep back files that are still being downloaded
  std::set<std::wstring> names;
  for (const auto& e : out) names.insert(ToLowerAscii(e.path().filename().wstring()));
  const auto now = fs::file_time_type::clock::now();
  out.erase(std::remove_if(out.begin(), out.end(), [&](const fs::directory_entry& e) {
    std::error_code fec;
    if (!e.is_regular_file(fec)) return false;
    const auto name = e.path().filename().wstring();
    const auto ext = SplitExt(name).second;
    if (!IsVideoExt(ext) && !IsSubtitleExt(ext)) return false;
    bool downloading = DelugeEnabled() && IsInUnfinishedTorrent(e.path());
    if (idle > 0)
    for (const wchar_t* control : {L".aria2", L".part", L".!qb", L".bc!", L".!ut", L".crdownload"})
      if (names.count(ToLowerAscii(name) + control)) downloading = true;
    if (!downloading && idle > 0) {
      const auto age = now - e.last_write_time(fec);  // positive: written that long ago
      if (!fec) {
        const auto zero = std::chrono::seconds(0);
        if (age >= zero && age < std::chrono::seconds(idle)) downloading = true;
        // a little ahead of our clock is the NAS's clock being off; far ahead is not a download
        else if (age < zero && age > -std::chrono::minutes(2)) downloading = true;
        if (!downloading && age < std::chrono::hours(72) && IsOpenForWriting(e.path())) downloading = true;
      }
    }
    if (downloading) t_in_progress.push_back(name);
    return downloading;
  }), out.end());
  return out;
}

void ForgetListErrors() { t_list_errors.clear(); }

void NoteListErrors(std::vector<Finding>& findings, std::vector<std::wstring>& console) {
  for (const auto& dir : t_list_errors) {
    console.push_back(L"Could not read the folder, skipped: " + dir);
    findings.push_back({"list-failed", dir, L"could not read this folder; its files were left out", {}});
  }
  t_list_errors.clear();
}

bool LoggedMove(Plan& plan, UndoLog& undo, const fs::path& from, const fs::path& to) {
  if (plan.stopped) return false;
  std::wstring error;
  if (!undo.Append({from, to}, &error)) {
    plan.stopped = true;
    plan.console.push_back(error + L" (stopped, nothing further moved)");
    plan.findings.push_back({"move-failed", from.wstring(), plan.console.back(), {}});
    return false;
  }
  if (MoveFileNoOverwrite(from, to, &error)) return true;
  plan.findings.push_back({"move-failed", from.wstring(), error, {}});
  if (!undo.DropLast(&error)) {
    plan.stopped = true;
    plan.console.push_back(error + L" (stopped, nothing further moved)");
  }
  return false;
}

bool IsSameName(const fs::path& from, const fs::path& to) {
  return Key(from) == Key(to) && !IsCaseOnlyRename(from, to);
}

std::pair<int, std::wstring> SeasonAndKind(const std::wstring& file, const fs::path& folder) {
  const auto folder_name = folder.filename().wstring();
  const auto parsed = FillFromFolder(ParseRaw(file), folder.wstring());
  int season = 0;
  if (!parsed.seasons.empty()) season = ParseNumber(parsed.seasons[0]).value_or(0);
  if (!season) season = SeasonNumber(parsed.title);
  if (!season) season = SeasonNumber(folder_name);
  if (!season) season = 1;

  static const std::wregex group(L"^\\s*\\[[^\\]]*\\]");
  static const std::wregex marker(L"\\b(?:(OVA|OAD|ONA|SP|Special)s?\\d*|(Part|Cour)\\s*(\\d+))\\b", std::regex::icase);
  const auto markers = [](const std::wstring& text) {
    std::set<std::wstring> out;
    for (std::wsregex_iterator it(text.begin(), text.end(), marker), end; it != end; ++it) {
      const auto& m = *it;
      auto name = ToLowerAscii(m[1].matched ? m[1].str() : m[2].str() + m[3].str());
      out.insert(name == L"special" ? std::wstring(L"sp") : name);
    }
    return out;
  };
  const auto in_folder = markers(folder_name);
  std::wstring kind;
  for (const auto& m : markers(std::regex_replace(SplitExt(file).first, group, L"")))
    if (!in_folder.count(m)) kind += (kind.empty() ? L"" : L" ") + m;
  return {season, kind};
}

void Walk(const fs::path& base, const Options& options, bool prune,
          const std::function<void(const WalkEntry&)>& visit) {
  std::set<std::wstring> skip;
  for (const auto& s : options.skip_folders) skip.insert(ToLowerAscii(s));

  std::function<void(const fs::path&)> walk = [&](const fs::path& root) {
    WalkEntry entry;
    entry.root = root;
    const auto kept_back = t_in_progress.size();
    bool marked = false;
    for (const auto& e : ListDir(root)) {
      std::error_code ec;
      const auto name = e.path().filename().wstring();
      if (ToLowerAscii(name) == kSkipMarker) marked = true;  // seen in the listing: no extra lookups
      (e.is_directory(ec) ? entry.dirs : entry.files).push_back(name);
    }
    if (prune) {
      if (marked) {  // the prototype skips a marked folder entirely
        t_in_progress.resize(kept_back);
        return;
      }
      auto& dirs = entry.dirs;
      dirs.erase(std::remove_if(dirs.begin(), dirs.end(), [&](const std::wstring& d) {
        return skip.count(ToLowerAscii(d)) || (!d.empty() && d[0] == L'.') || d == L"__pycache__" ||
               d == kDuplicatesFolder || d == kOriginalsFolder;
      }), dirs.end());
    }
    visit(entry);
    for (const auto& d : entry.dirs) walk(root / d);
  };
  walk(base);
}

std::vector<ShowFolder> ListShows(const fs::path& root) {
  std::vector<ShowFolder> shows;
  const auto sorted_dirs = [](const fs::path& dir) {
    std::vector<std::wstring> names;
    for (const auto& e : ListDir(dir)) {
      std::error_code ec;
      if (e.is_directory(ec)) names.push_back(e.path().filename().wstring());
    }
    std::sort(names.begin(), names.end());
    return names;
  };
  for (const auto& year : sorted_dirs(root)) {
    if (!IsYearName(year)) continue;
    for (const auto& season : sorted_dirs(root / year)) {
      if (!IsSeasonName(season)) continue;
      for (const auto& show : sorted_dirs(root / year / season))
        shows.push_back({year, season, show, root / year / season / show});
    }
  }
  return shows;
}

fs::path MediaFolder(const fs::path& root, int year, const std::wstring& season,
                     const std::wstring& title) {
  return root / std::to_wstring(year) / Capitalize(season) / FolderName(title);
}

MoveSink::Result MoveSink::Move(const fs::path& from, const fs::path& to,
                                const std::string& reason, const fs::path* logical_from) {
  const auto& source = logical_from ? *logical_from : from;
  if (IsSameName(source, to)) {
    ++plan_.counts["unchanged"];
    return Result::Unchanged;
  }
  std::error_code ec;
  const auto key = Key(to);
  // A case-only rename finds itself at the destination; anything else there is a conflict.
  const bool itself = IsCaseOnlyRename(source, to) && fs::equivalent(from, to, ec);
  if (claimed_.count(key) || (!itself && fs::exists(to, ec))) {
    ++plan_.counts["conflict"];
    plan_.log.push_back(L"[conflict] " + from.wstring() + L"\n      -> " + to.wstring() +
                        L"  (destination already exists / planned; left in place)");
    plan_.console.push_back(plan_.log.back());
    plan_.findings.push_back({"conflict", from.wstring(), L"destination already exists: " + to.wstring(), {}});
    return Result::Conflict;
  }
  claimed_.insert(key);
  if (undo_ && !LoggedMove(plan_, *undo_, from, to)) return Result::Failed;
  plan_.items.push_back({{from, to}, reason});
  return Result::Done;
}

}  // namespace detail

////////////////////////////////////////////////////////////////////////////////

namespace {

bool IsAlreadyOrganized(const fs::path& path, const fs::path& root) {
  const auto rel = path.lexically_relative(root);
  if (rel.empty() || rel == "." || *rel.begin() == "..") return false;
  std::vector<std::wstring> parts;
  for (const auto& p : rel) parts.push_back(p.wstring());
  if (parts.size() >= 2 && parts[0] == L"Unknown") return true;
  return parts.size() >= 3 && IsYearName(parts[0]) && IsSeasonName(parts[1]);
}

void Say(Plan& plan, const std::wstring& line) { plan.console.push_back(line); }

void Review(Plan& plan, const std::wstring& file, const std::wstring& title, const MatchOutcome& m) {
  Finding f;
  f.kind = m.candidates.empty() ? "no-match" : "low-match";
  f.path = file;
  f.reason = L"no confident AniList match for '" + title + L"'";
  for (const auto& c : m.candidates) {
    f.details.push_back(c.media.romaji + L" (" + std::to_wstring(c.media.season_year.value_or(0)) + L" " +
                        Capitalize(c.media.season) + L", " + c.media.format + L") " + Percent(c.score) +
                        L" [AniList " + std::to_wstring(c.media.id) + L"]");
  }
  plan.findings.push_back(std::move(f));
}

// _episode_key: (season, kind, episode) of a video, or none.
using VideoKey = std::tuple<int, std::wstring, int>;

std::optional<VideoKey> EpisodeKey(const std::wstring& filename, const fs::path& folder) {
  const auto r = FillFromFolder(ParseRaw(filename), folder.wstring());
  if (r.episodes.size() != 1) return std::nullopt;
  const auto episode = ParseNumber(r.episodes[0]);
  if (!episode) return std::nullopt;
  const auto [season, kind] = SeasonAndKind(filename, folder);
  return VideoKey{season, kind, *episode};
}

void ReportDuplicates(Plan& plan, const std::vector<std::pair<fs::path, std::set<std::wstring>>>& touched,
                      const std::vector<std::pair<fs::path, fs::path>>& clashes) {
  struct Group { fs::path folder; int season, ep; std::vector<std::wstring> files; };
  std::vector<Group> groups;
  for (const auto& [folder, planned] : touched) {
    auto names = planned;
    for (const auto& e : ListDir(folder))
      if (IsVideoExt(SplitExt(e.path().filename().wstring()).second)) names.insert(e.path().filename().wstring());
    std::map<VideoKey, std::vector<std::wstring>> by_ep;
    for (const auto& name : names)
      if (const auto key = EpisodeKey(name, folder)) by_ep[*key].push_back(name);
    for (auto& [key, files] : by_ep) {
      if (files.size() < 2) continue;
      std::sort(files.begin(), files.end());
      groups.push_back({folder, std::get<0>(key), std::get<2>(key), files});
    }
  }

  if (groups.empty() && clashes.empty()) {
    Say(plan, L"\nNo duplicate episodes found.");
    return;
  }
  Say(plan, L"\n=== Possible duplicates: " + std::to_wstring(groups.size()) +
                L" episode(s) with more than one copy, " + std::to_wstring(clashes.size()) +
                L" file(s) left in place because the same name already exists ===");
  for (const auto& g : groups) {
    Say(plan, L"\n" + g.folder.wstring() + L"\n  S" + Num2(g.season) + L" E" + Num2(g.ep) + L":");
    std::vector<std::wstring> names;
    for (const auto& f : g.files) {
      Say(plan, L"    " + f);
      names.push_back(f);
    }
    plan.findings.push_back({"duplicate", g.folder.wstring(),
                             L"S" + Num2(g.season) + L"E" + Num2(g.ep) + L" has more than one copy", names});
  }
  for (const auto& [src, dest] : clashes)
    Say(plan, L"\nSame name exists: " + src.wstring() + L"\n  already at: " + dest.wstring());
}

}  // namespace

////////////////////////////////////////////////////////////////////////////////
// organize.py

Plan PlanOrganize(const Options& options, Matcher& matcher, const Relations& relations) {
  TakeInProgressFiles();  // start counting from here
  ForgetListErrors();
  if (options.undo) ForgetMovedSources();
  Plan plan;
  MoveSink sink(plan, options.undo);
  const auto& root = options.root;

  std::map<std::wstring, fs::path> video_index;  // stem -> folder
  std::vector<std::pair<fs::path, std::wstring>> entries;
  Walk(root, options, true, [&](const WalkEntry& e) {
    for (const auto& f : e.files) {
      if (IsVideoExt(SplitExt(f).second)) video_index[VideoStem(f)] = e.root;
      entries.emplace_back(e.root, f);
    }
  });
  std::stable_sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
    return !IsSubtitleExt(SplitExt(a.second).second) && IsSubtitleExt(SplitExt(b.second).second);
  });

  // Subtitles only follow a video that really moved. Keys are a stem, or folder + stem.
  std::map<std::wstring, fs::path> moved_videos;
  std::map<std::wstring, std::wstring> renamed_stems;
  std::map<std::wstring, int> unmoved_here;  // by folder + stem
  std::set<std::wstring> seen_stems;
  std::vector<std::pair<fs::path, std::set<std::wstring>>> touched;
  std::vector<std::pair<fs::path, fs::path>> clashes;

  for (const auto& [dir, file] : entries) {
    const auto file_path = dir / file;
    const auto ext = SplitExt(file).second;
    const bool is_sub = IsSubtitleExt(ext);
    if (!IsVideoExt(ext) && !is_sub) continue;
    if (IsAlreadyOrganized(dir, root)) {
      Say(plan, L"Already organized path, skipping: " + file);
      continue;
    }
    std::error_code ec;
    if (!fs::is_regular_file(file_path, ec)) continue;

    const auto stem = VideoStem(file);
    const auto here = Key(dir / stem);
    if (!is_sub) {
      ++unmoved_here[here];
      seen_stems.insert(stem);
    } else if (unmoved_here[here] > 0 || (seen_stems.count(stem) && !moved_videos.count(stem))) {
      Say(plan, L"Video not moved, subtitle stays with it: " + file);
      continue;
    }
    std::optional<std::wstring> new_title;
    std::optional<int> new_episode;
    const bool extra = !is_sub && IsExtra(file);
    fs::path dest_folder;
    std::optional<std::wstring> forced_name;  // set by the movie/OVA rule

    auto in_moved = moved_videos.find(here);
    if (in_moved == moved_videos.end()) in_moved = moved_videos.find(stem);
    const auto in_index = video_index.find(stem);
    if (is_sub && in_moved != moved_videos.end()) {
      dest_folder = in_moved->second;
    } else if (is_sub && in_index != video_index.end() && IsAlreadyOrganized(in_index->second, root)) {
      dest_folder = in_index->second;
    } else {
      std::wstring guess;
      int episode = 0;
      if (extra) {
        guess = ExtraTitle(file);
        if (guess.empty()) continue;
      } else {
        const auto parsed = ParseFilename(file, dir.wstring());
        if (parsed.title.empty() || !parsed.episode || !*parsed.episode) {
          const auto movie = (options.movie_rule && !is_sub) ? PlanMovieFile(options, matcher, dir, file, plan)
                                                              : std::nullopt;
          if (!movie) {
            Say(plan, L"Skipping: " + file);
            continue;
          }
          dest_folder = movie->folder;
          forced_name = movie->name;
        }
        guess = parsed.title;
        episode = parsed.episode.value_or(0);
      }

      if (!forced_name) {
        MatchOutcome outcome = matcher.Match(guess);
        if (outcome.kind == MatchOutcome::Kind::Review) {
          Say(plan, L"Needs review: " + file);
          Review(plan, file_path.wstring(), guess, outcome);
          continue;
        }
        if (outcome.kind == MatchOutcome::Kind::Failed) {
          Say(plan, L"AniList lookup failed for '" + guess + L"', file left in place");
          plan.findings.push_back({"lookup-failed", file_path.wstring(), L"AniList lookup failed for '" + guess + L"'", {}});
          continue;
        }

        auto entry = outcome.entry;  // Unknown -> empty entry
        if (entry.id && !extra) {
          const auto [new_id, new_ep] = relations.Redirect(*entry.id, episode);
          if (new_id != *entry.id) {
            if (const auto target = matcher.MediaById(new_id)) {
              Say(plan, L"Relation: " + entry.title.value_or(L"") + L" ep " + std::to_wstring(episode) + L" -> " +
                            target->title.value_or(L"") + L" ep " + std::to_wstring(new_ep));
              entry = *target;
              new_title = matcher.RomajiTitle(new_id, target->title.value_or(L""));
              new_episode = new_ep;
            }
          }
        }

        const bool identified = entry.title && entry.year && entry.season;
        if (extra && !identified) continue;
        if (!identified) {
          Say(plan, L"\u26A0\uFE0F AniList lookup failed for '" + guess + L"', using fallback");
          dest_folder = root / L"Unknown" / FolderName(guess);
        } else {
          dest_folder = MediaFolder(root, *entry.year, *entry.season, *entry.title);
        }

      }
    }

    std::wstring dest_name = file;
    if (forced_name) {
      dest_name = *forced_name;
    } else if (!is_sub && !extra) {
      dest_name = BuildNewName(file, new_title, new_episode, dir.wstring());
    } else if (const auto own = renamed_stems.find(here); own != renamed_stems.end()) {
      dest_name = own->second + file.substr(stem.size());
    } else if (const auto any = renamed_stems.find(stem); any != renamed_stems.end()) {
      dest_name = any->second + file.substr(stem.size());
    }
    const auto dest_path = dest_folder / dest_name;

    if (fs::exists(dest_path, ec)) {
      Say(plan, L"Destination exists, skipping: " + dest_path.wstring());
      if (!is_sub) clashes.emplace_back(file_path, dest_path);
      plan.findings.push_back({"conflict", file_path.wstring(), L"destination already exists: " + dest_path.wstring(), {}});
      continue;
    }

    if (!is_sub) {
      auto t = std::find_if(touched.begin(), touched.end(), [&](const auto& x) { return x.first == dest_folder; });
      if (t == touched.end()) touched.emplace_back(dest_folder, std::set<std::wstring>{dest_name});
      else t->second.insert(dest_name);
    }
    const auto result = sink.Move(file_path, dest_path, "move");
    if (!is_sub && (result == MoveSink::Result::Done || result == MoveSink::Result::Unchanged)) {
      --unmoved_here[here];
      moved_videos[here] = moved_videos[stem] = dest_folder;
      if (!extra) renamed_stems[here] = renamed_stems[stem] = SplitExt(dest_name).first;
    }
    if (result == MoveSink::Result::Done || (result == MoveSink::Result::Failed && !plan.stopped))
      Say(plan, std::wstring(options.undo ? L"Moving: " : L"[dry run] Would move: ") + file + L" \u2192 " + dest_path.wstring());
  }
  ReportDuplicates(plan, touched, clashes);
  NoteInProgress(plan);
  return plan;
}

}  // namespace organize
