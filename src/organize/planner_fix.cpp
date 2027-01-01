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

// fix.py and dedupe.py

#include <algorithm>
#include <chrono>
#include <map>
#include <regex>
#include <set>
#include <tuple>

#include "organize/internal.h"
#include "organize/parse.h"
#include "organize/planner.h"
#include "organize/text.h"

namespace organize {

using namespace detail;

std::pair<std::optional<Media>, double> LookupFolder(ICatalog& catalog, const std::wstring& name) {
  for (const auto& query : SearchVariants(name)) {
    const auto media = catalog.Search(query, 6);
    if (!media) return {std::nullopt, 0.0};
    if (media->empty()) continue;
    const Media* best = nullptr;
    double best_score = -1.0;
    for (const auto& m : *media) {
      const double score = Similarity(name, m);
      if (score > best_score) { best = &m; best_score = score; }
    }
    return {*best, best_score};
  }
  return {std::nullopt, 0.0};
}

namespace {

constexpr double kSameShowShortcut = 0.90;  // near-identical titles are trusted

bool HasSeasonWords(const std::wstring& title) {
  static const std::wregex words(
      L"(\\d+(st|nd|rd|th)\\s+season|season\\s*\\d+|\\bpart\\s*\\d+|\\bcour\\s*\\d+|\\b(II|III|IV|V)\\b)",
      std::regex::icase);
  return std::regex_search(title, words);
}

struct FixContext {
  const Options& options;
  Matcher& matcher;
  ICatalog& lookup;
  const Relations& relations;
  Plan& plan;
  MoveSink& sink;
  std::optional<std::pair<fs::path, fs::path>> remap;  // (actual, planned) folder in a preview
  std::map<std::pair<std::wstring, int>, bool> same_cache;

  void Log(const std::wstring& kind, const std::wstring& text) {
    plan.log.push_back(L"[" + kind + L"] " + text);
    plan.console.push_back(plan.log.back());
  }

  fs::path Logical(const fs::path& path) const {
    if (remap && !options.undo) {
      const auto p = path.wstring();
      const auto prefix = remap->first.wstring();
      if (p.compare(0, prefix.size(), prefix) == 0) return fs::path(remap->second.wstring() + p.substr(prefix.size()));
    }
    return path;
  }

  // Does this file title refer to the show the folder is already for? A file that
  // says season 2+ can only be vouched for by AniList, not by title similarity.
  bool IsSameShow(const std::wstring& title, const std::optional<Media>& folder_best, int season_num) {
    if (!folder_best || title.empty()) return false;
    const auto key = std::make_pair(title, folder_best->id);
    const auto cached = same_cache.find(key);
    if (cached != same_cache.end()) return cached->second;

    const bool folder_is_later = HasSeasonWords(folder_best->romaji) || HasSeasonWords(folder_best->english);
    const int folder_season = SeasonNumber(folder_best->romaji);
    const bool other_season = season_num > 1 && folder_season > 1 && folder_season != season_num;
    bool same;
    if ((season_num <= 1 || folder_is_later) && !other_season && Similarity(title, *folder_best) >= kSameShowShortcut) {
      same = true;
    } else {
      const auto candidates = matcher.SearchWithFallback(title);
      const Candidate* top = nullptr;
      if (candidates)
        for (const auto& c : *candidates)
          if (!top || c.score > top->score) top = &c;
      same = top && top->media.id == folder_best->id &&
             (season_num <= 1 || (folder_is_later && !other_season) || HasSeason(top->media, season_num));
    }
    return same_cache[key] = same;
  }
};

void ProcessFolder(FixContext& c, const fs::path& files_root, const fs::path& cur_folder,
                   const std::optional<Media>& folder_best, bool unknown) {
  const auto& root = c.options.root;
  std::vector<std::wstring> videos, subs, extras;
  for (const auto& e : ListDir(files_root)) {
    std::error_code ec;
    if (!e.is_regular_file(ec)) continue;
    const auto name = e.path().filename().wstring();
    const auto ext = SplitExt(name).second;
    if (IsVideoExt(ext)) (IsExtra(name) ? extras : videos).push_back(name);
    else if (IsSubtitleExt(ext)) subs.push_back(name);
  }
  std::sort(videos.begin(), videos.end());
  std::sort(subs.begin(), subs.end());
  std::sort(extras.begin(), extras.end());
  std::map<std::wstring, std::pair<fs::path, std::wstring>> stem_map;  // old stem -> (folder, new stem)

  if (unknown) {  // NCOP/NCED/PV found in Unknown\: into their show's folder, name kept
    for (const auto& f : extras) {
      const auto etitle = ExtraTitle(f);
      if (etitle.empty()) continue;
      const auto m = c.matcher.Match(etitle);
      if (m.kind != MatchOutcome::Kind::Matched || !m.entry.title || !m.entry.year || !m.entry.season) {
        ++c.plan.counts["left"];
        continue;
      }
      const auto dest = MediaFolder(root, *m.entry.year, *m.entry.season, *m.entry.title) / f;
      if (c.sink.Move(files_root / f, dest, "extra") == MoveSink::Result::Done) {
        ++c.plan.counts["extra"];
        c.Log(L"extra", f + L"\n      => " + RelPath(dest.parent_path(), root));
      }
    }
  }

  for (const auto& f : videos) {
    const auto parsed = ParseFilename(f, files_root.wstring());
    if (parsed.title.empty() || !parsed.episode || !*parsed.episode) {
      // No episode number: a movie/OVA with its own AniList entry? Then it gets the standard name.
      const auto movie = c.options.movie_rule ? PlanMovieFile(c.options, c.matcher, files_root, f, c.plan) : std::nullopt;
      if (!movie) {
        ++c.plan.counts["left"];
        continue;
      }
      const auto src = files_root / f;
      const auto dest = movie->folder / movie->name;
      const auto logical = c.Logical(src);
      if (IsSameName(logical, dest)) {
        ++c.plan.counts["unchanged"];
        stem_map[SplitExt(f).first] = {movie->folder, SplitExt(movie->name).first};
      } else if (c.sink.Move(src, dest, "move", &logical) == MoveSink::Result::Done) {
        stem_map[SplitExt(f).first] = {movie->folder, SplitExt(movie->name).first};
        ++c.plan.counts["move"];
        c.Log(L"move", f + L"\n      -> " + movie->name + L"  => " + RelPath(movie->folder, root));
      }
      continue;
    }

    std::optional<std::wstring> new_title;
    std::optional<int> new_ep;
    fs::path dest_folder;
    std::string reason;
    std::optional<int> media_id;

    if (!unknown && c.IsSameShow(parsed.title, folder_best, parsed.season)) {
      media_id = folder_best->id;
      dest_folder = cur_folder;
      reason = "rename";
    } else {
      const auto m = c.matcher.Match(parsed.title);
      if (m.kind == MatchOutcome::Kind::Review) {
        Finding finding;
        finding.kind = m.candidates.empty() ? "no-match" : "low-match";
        finding.path = (files_root / f).wstring();
        finding.reason = L"no confident AniList match for '" + parsed.title + L"'";
        for (const auto& cand : m.candidates)
          finding.details.push_back(cand.media.romaji + L" " + Percent(cand.score) + L" [AniList " +
                                    std::to_wstring(cand.media.id) + L"]");
        c.plan.findings.push_back(std::move(finding));
      }
      if (m.kind != MatchOutcome::Kind::Matched || !m.entry.title || !m.entry.year || !m.entry.season) {
        ++c.plan.counts["left"];
        c.Log(L"left", (files_root / f).wstring() + L"  (no confident AniList match)");
        continue;
      }
      media_id = m.entry.id;
      if (!unknown && folder_best && media_id && *media_id == folder_best->id) {
        dest_folder = cur_folder;
        reason = "rename";
      } else {
        dest_folder = MediaFolder(root, *m.entry.year, *m.entry.season, *m.entry.title);
        reason = unknown ? "unknown" : "move";
      }
    }

    if (media_id) {
      const auto [tid, tep] = c.relations.Redirect(*media_id, *parsed.episode);
      if (tid != *media_id) {
        const auto target = c.matcher.MediaById(tid);
        if (target && target->year && target->season) {
          dest_folder = MediaFolder(root, *target->year, *target->season, *target->title);
          new_title = c.matcher.RomajiTitle(tid, target->title.value_or(L""));
          new_ep = tep;
          reason = "move";
        }
      }
    }

    const auto new_name = BuildNewName(f, new_title, new_ep, files_root.wstring());
    const auto src = files_root / f;
    const auto dest = dest_folder / new_name;
    const auto logical = c.Logical(src);
    if (IsSameName(logical, dest)) {
      ++c.plan.counts["unchanged"];
      stem_map[SplitExt(f).first] = {dest_folder, SplitExt(new_name).first};
      continue;
    }
    if (c.sink.Move(src, dest, reason, &logical) == MoveSink::Result::Done) {
      stem_map[SplitExt(f).first] = {dest_folder, SplitExt(new_name).first};
      ++c.plan.counts[reason];
      const auto where = reason == "rename" ? std::wstring() : L"  => " + RelPath(dest_folder, root);
      c.Log(std::wstring(reason.begin(), reason.end()), f + L"\n      -> " + new_name + where);
    }
  }

  for (const auto& f : subs) {
    const auto stem = VideoStem(f);
    const auto it = stem_map.find(stem);
    if (it == stem_map.end()) continue;
    const auto dest = it->second.first / (it->second.second + f.substr(stem.size()));
    const auto src = files_root / f;
    const auto logical = c.Logical(src);
    if (!IsSameName(logical, dest)) c.sink.Move(src, dest, "rename", &logical);
  }
}

}  // namespace

Plan PlanFix(const Options& options, Matcher& matcher, ICatalog& folder_lookup,
             const Relations& relations) {
  TakeInProgressFiles();
  ForgetListErrors();
  if (options.undo) ForgetMovedSources();
  Plan plan;
  for (const char* k : {"extra", "folder", "rename", "move", "unknown", "conflict", "unchanged", "left"})
    plan.counts[k] = 0;
  MoveSink sink(plan, options.undo);
  FixContext c{options, matcher, folder_lookup, relations, plan, sink, std::nullopt, {}};
  const auto& base = options.root;

  const auto shows = ListShows(base);
  std::set<fs::path> emptied;
  int index = 0;
  for (const auto& show : shows) {
    plan.console.push_back(L"--- [" + std::to_wstring(++index) + L"/" + std::to_wstring(shows.size()) + L"] " +
                           RelPath(show.path, base));
    auto [best, score] = LookupFolder(folder_lookup, show.name);
    if (score < kFolderMatchMin) best = std::nullopt;

    // Folder names are romaji: rename the show folder itself when AniList's differs.
    c.remap.reset();
    auto target_path = show.path;
    if (best) {
      const auto romaji = best->BestTitle();
      const auto wanted = show.path.parent_path() / FolderName(romaji);
      if (!IsSameName(show.path, wanted)) {
        std::error_code ec;
        const bool itself = IsCaseOnlyRename(show.path, wanted) && fs::equivalent(show.path, wanted, ec);
        if (!itself && fs::exists(wanted, ec)) {
          ++plan.counts["conflict"];
          c.Log(L"conflict", L"folder " + show.name + L"\n      -> " + wanted.filename().wstring() +
                                 L"  (a folder with that name already exists; left as is - merge by hand)");
          plan.findings.push_back({"folder-conflict", show.path.wstring(),
                                   L"a folder named '" + wanted.filename().wstring() + L"' already exists", {}});
        } else {
          ++plan.counts["folder"];
          c.Log(L"folder", RelPath(show.path, base) + L"\n      -> " + RelPath(wanted, base));
          target_path = wanted;
        }
      }
    }
    auto actual_path = show.path;
    if (options.undo && target_path != show.path) {
      if (LoggedMove(plan, *options.undo, show.path, target_path)) {
        plan.items.push_back({{show.path, target_path}, "folder"});
        actual_path = target_path;
      } else {
        continue;
      }
    } else if (target_path != show.path) {
      c.remap = std::make_pair(show.path, target_path);
      plan.items.push_back({{show.path, target_path}, "folder"});
    }
    Walk(actual_path, options, true, [&](const WalkEntry& e) {
      ProcessFolder(c, e.root, target_path, best, false);
      emptied.insert(e.root);
    });
  }

  const auto unknown_path = base / L"Unknown";
  std::error_code ec;
  if (fs::is_directory(unknown_path, ec)) {
    Walk(unknown_path, options, true, [&](const WalkEntry& e) {
      ProcessFolder(c, e.root, e.root, std::nullopt, true);
      emptied.insert(e.root);
    });
  }

  if (options.undo) {  // remove only folders left empty
    std::vector<fs::path> dirs(emptied.begin(), emptied.end());
    std::sort(dirs.begin(), dirs.end(), [](const auto& a, const auto& b) { return a.wstring().size() > b.wstring().size(); });
    for (const auto& d : dirs) {
      std::error_code e2;
      if (fs::is_directory(d, e2) && fs::is_empty(d, e2)) fs::remove(d, e2);
    }
  }

  plan.console.push_back(std::wstring(L"\n=== Summary (") + (options.undo ? L"APPLIED" : L"dry run") + L") ===");
  for (const char* k : {"extra", "folder", "rename", "move", "unknown", "conflict", "unchanged", "left"}) {
    auto n = std::to_wstring(plan.counts[k]);
    n.insert(0, n.size() < 5 ? 5 - n.size() : 0, L' ');
    plan.console.push_back(L"  " + n + L"  " + std::wstring(k, k + strlen(k)));
  }
  NoteInProgress(plan);
  return plan;
}

////////////////////////////////////////////////////////////////////////////////
// dedupe.py

Plan PlanDedupe(const Options& options) {
  TakeInProgressFiles();
  ForgetListErrors();
  if (options.undo) ForgetMovedSources();
  Plan plan;
  const auto& base = options.root;
  const bool apply = options.undo != nullptr;
  int resolved = 0, unresolved = 0, moved = 0;

  const auto rank = [&](const std::wstring& group) -> int {
    for (size_t i = 0; i < options.preferred_groups.size(); ++i)
      if (ToLowerAscii(options.preferred_groups[i]) == group) return static_cast<int>(i);
    return -1;
  };

  struct Copy { std::wstring name, group; int version; fs::file_time_type mtime; };
  // The same number in another season, or an OVA / special, is a different episode.
  using Slot = std::tuple<int, std::wstring, int>;  // season, kind, episode
  const auto slot_of = [](const std::wstring& name, const fs::path& folder, int episode) {
    const auto [season, kind] = SeasonAndKind(name, folder);
    return Slot{season, kind, episode};
  };
  const auto slot_label = [](const Slot& slot) {
    const auto& [season, kind, episode] = slot;
    return (season > 1 ? L"S" + Num2(season) : std::wstring()) + L"E" + Num2(episode) +
           (kind.empty() ? std::wstring() : L" (" + kind + L")");
  };

  for (const auto& show : ListShows(base)) {
    const auto& folder = show.path;
    std::map<Slot, std::vector<Copy>> by_ep;
    for (const auto& e : ListDir(folder)) {  // top level only; Duplicates\ is a subfolder
      std::error_code ec;
      const auto name = e.path().filename().wstring();
      if (!e.is_regular_file(ec) || !IsVideoExt(SplitExt(name).second) || IsExtra(name)) continue;
      const auto parsed = ParseFilename(name, folder.wstring());
      if (!parsed.episode || !*parsed.episode) continue;
      const auto raw = ParseRaw(name);
      const auto version = ParseNumber(raw.version).value_or(1);
      by_ep[slot_of(name, folder, *parsed.episode)].push_back({name, ToLowerAscii(Strip(raw.group)), version, e.last_write_time(ec)});
    }

    // A group is a "batch" in this folder when >= 3 of its videos were written within 30 minutes of
    // each other (downloaded together); weekly releases are spread over weeks.
    std::map<std::wstring, std::vector<fs::file_time_type>> times;
    for (const auto& [ep, copies] : by_ep)
      for (const auto& c : copies) times[c.group].push_back(c.mtime);
    {  // videos already parked in Duplicates\ keep their write times, so they count too
      std::error_code pec;
      const auto pdir = folder / kDuplicatesFolder;
      if (fs::is_directory(pdir, pec))
        for (const auto& e : ListDir(pdir)) {
          const auto n = e.path().filename().wstring();
          if (e.is_regular_file(pec) && IsVideoExt(SplitExt(n).second) && !IsExtra(n))
            times[ToLowerAscii(Strip(ParseRaw(n).group))].push_back(e.last_write_time(pec));
        }
    }
    std::set<std::wstring> batch_groups;
    for (auto& [group, v] : times) {
      std::sort(v.begin(), v.end());
      for (size_t i = 0; i + 2 < v.size(); ++i)
        if (v[i + 2] - v[i] <= std::chrono::minutes(30)) { batch_groups.insert(group); break; }
    }

    // A batch copy that was parked by hand while a non-batch copy stayed: swap them back (batch always wins).
    {
      std::error_code dec;
      const auto dup_dir = folder / kDuplicatesFolder;
      if (fs::is_directory(dup_dir, dec)) {
        const auto related_of = [&](const fs::path& dir, const std::wstring& video) {
          std::vector<std::wstring> r{video};
          const auto stem = SplitExt(video).first;
          for (const auto& e : ListDir(dir)) {
            const auto n = e.path().filename().wstring();
            if (IsSubtitleExt(SplitExt(n).second) && VideoStem(n) == stem) r.push_back(n);
          }
          return r;
        };
        for (const auto& e : ListDir(dup_dir)) {
          const auto name = e.path().filename().wstring();
          if (!e.is_regular_file(dec) || !IsVideoExt(SplitExt(name).second) || IsExtra(name)) continue;
          const auto parsed = ParseFilename(name, folder.wstring());
          if (!parsed.episode || !*parsed.episode) continue;
          const auto it = by_ep.find(slot_of(name, folder, *parsed.episode));
          if (it == by_ep.end()) continue;
          const auto parked_group = ToLowerAscii(Strip(ParseRaw(name).group));
          if (!batch_groups.count(parked_group)) continue;
          if (std::any_of(it->second.begin(), it->second.end(), [&](const Copy& k) { return batch_groups.count(k.group) != 0; })) continue;
          // all kept copies are non-batch: bring this one back, park them
          const auto label = RelPath(folder, base) + L"  " + slot_label(it->first);
          plan.console.push_back(std::wstring(L"[") + (apply ? L"swapped" : L"would swap") + L"] " + label + L": batch copy back: " + name);
          // Each group is a video followed by its subtitles: they stay with a video that does not move.
          // Park first, then restore, so names never collide.
          const auto move_group = [&](const fs::path& from_dir, const fs::path& to_dir, const std::wstring& video) {
            const auto related = related_of(from_dir, video);
            for (size_t i = 0; i < related.size(); ++i) {
              const auto src = from_dir / related[i];
              const auto dest = to_dir / related[i];
              std::error_code xec;
              const bool exists = fs::exists(dest, xec);
              if (exists) plan.console.push_back(L"   (skipped, exists: " + dest.filename().wstring() + L")");
              if (exists || (apply && !LoggedMove(plan, *options.undo, src, dest))) {
                if (i == 0) break;
                continue;
              }
              plan.items.push_back({{src, dest}, "duplicate"});
            }
          };
          for (const auto& k : it->second) move_group(folder, dup_dir, k.name);
          move_group(dup_dir, folder, name);
          ++resolved;
        }
      }
    }

    // Durable marker: videos parked in Duplicates\ whose episode is kept from a batch group are listed
    // as findings, so the user can go back later and match the release. Survives apply and rescans.
    {
      std::error_code dec;
      const auto dup_dir = folder / kDuplicatesFolder;
      if (fs::is_directory(dup_dir, dec)) {
        for (const auto& e : ListDir(dup_dir)) {
          const auto name = e.path().filename().wstring();
          if (!e.is_regular_file(dec) || !IsVideoExt(SplitExt(name).second) || IsExtra(name)) continue;
          const auto parsed = ParseFilename(name, folder.wstring());
          if (!parsed.episode || !*parsed.episode) continue;
          const auto it = by_ep.find(slot_of(name, folder, *parsed.episode));
          if (it == by_ep.end()) continue;
          const auto parked_group = ToLowerAscii(Strip(ParseRaw(name).group));
          for (const auto& k : it->second)
            if (batch_groups.count(k.group) && k.group != parked_group) {
              plan.findings.push_back({"duplicate-batch", folder.wstring(),
                                       slot_label(it->first) + L": kept batch copy, other release parked in Duplicates",
                                       {k.name, std::wstring(kDuplicatesFolder) + L"\\" + name}});
              break;
            }
        }
      }
    }

    for (auto& [ep, copies] : by_ep) {
      if (copies.size() < 2) continue;
      const auto label = RelPath(folder, base) + L"  " + slot_label(ep);
      const Copy* batch_keep = nullptr;
      {
        std::set<std::wstring> groups;
        for (const auto& c : copies) groups.insert(c.group);
        std::vector<const Copy*> from_batch;
        std::set<std::wstring> batch_here;
        for (const auto& c : copies)
          if (batch_groups.count(c.group)) { from_batch.push_back(&c); batch_here.insert(c.group); }
        if (batch_here.size() == 1 && groups.size() > 1) {
          std::stable_sort(from_batch.begin(), from_batch.end(), [](const Copy* a, const Copy* b) { return a->version > b->version; });
          if (from_batch.size() == 1 || from_batch[0]->version != from_batch[1]->version) batch_keep = from_batch[0];
        }
      }
      std::vector<int> ranks;
      for (const auto& c : copies) ranks.push_back(rank(c.group));
      if (!batch_keep && std::any_of(ranks.begin(), ranks.end(), [](int r) { return r < 0; })) {
        ++unresolved;
        plan.console.push_back(L"[unresolved: group not in preference list] " + label);
        std::vector<std::wstring> names;
        for (const auto& c : copies) { plan.console.push_back(L"      " + c.name); names.push_back(c.name); }
        plan.findings.push_back({"duplicate-unresolved", folder.wstring(), slot_label(ep) + L": group not in preference list", names});
        continue;
      }
      const int best = *std::min_element(ranks.begin(), ranks.end());
      std::vector<const Copy*> top;
      if (batch_keep) top.push_back(batch_keep);
      else for (size_t i = 0; i < copies.size(); ++i) if (ranks[i] == best) top.push_back(&copies[i]);
      if (top.size() > 1) {
        std::stable_sort(top.begin(), top.end(), [](const Copy* a, const Copy* b) { return a->version > b->version; });
        if (top[0]->version == top[1]->version) {
          ++unresolved;
          plan.console.push_back(L"[unresolved: same group, same version] " + label);
          std::vector<std::wstring> names;
          for (const auto* c : top) { plan.console.push_back(L"      " + c->name); names.push_back(c->name); }
          plan.findings.push_back({"duplicate-unresolved", folder.wstring(), slot_label(ep) + L": same group, same version", names});
          continue;
        }
      }
      const Copy* keep = top[0];
      ++resolved;
      plan.console.push_back(std::wstring(L"[") + (apply ? L"moved" : L"would move") + L"] " + label + L": keep " + keep->name);
      for (const auto& c : copies) {
        if (&c == keep) continue;
        plan.console.push_back(L"      -> " + std::wstring(kDuplicatesFolder) + L"\\" + c.name);
        // the video plus subtitles that share its stem
        const auto stem = SplitExt(c.name).first;
        std::vector<std::wstring> related{c.name};
        for (const auto& e : ListDir(folder)) {
          const auto n = e.path().filename().wstring();
          if (IsSubtitleExt(SplitExt(n).second) && VideoStem(n) == stem) related.push_back(n);
        }
        for (size_t i = 0; i < related.size(); ++i) {
          const auto& f = related[i];
          const auto src = folder / f;
          const auto dest = folder / kDuplicatesFolder / f;
          std::error_code ec;
          const bool exists = fs::exists(dest, ec);
          if (exists) plan.console.push_back(L"   (already in " + std::wstring(kDuplicatesFolder) + L": " + f + L")");
          if (exists || (apply && !LoggedMove(plan, *options.undo, src, dest))) {
            if (i == 0) break;  // the video stays: so do its subtitles
            continue;
          }
          plan.items.push_back({{src, dest}, "duplicate"});
        }
        ++moved;
      }
    }
  }
  plan.console.push_back(std::wstring(L"\n=== ") + (apply ? L"APPLIED" : L"dry run") + L": " + std::to_wstring(resolved) +
                         L" episode(s) resolved (" + std::to_wstring(moved) + L" video file(s) " +
                         (apply ? L"moved" : L"would move") + L"), " + std::to_wstring(unresolved) + L" left for you ===");
  NoteInProgress(plan);
  return plan;
}

Plan CheckSubtitles(const Options& options) {
  using namespace detail;
  ForgetListErrors();
  Plan plan;
  for (const auto& show : ListShows(options.root)) {
    std::set<std::wstring> video_stems;
    std::vector<std::wstring> subtitles;
    for (const auto& e : ListDir(show.path)) {
      std::error_code ec;
      if (!e.is_regular_file(ec)) continue;
      const auto name = e.path().filename().wstring();
      const auto ext = SplitExt(name).second;
      if (IsVideoExt(ext)) video_stems.insert(ToLowerAscii(SplitExt(name).first));
      else if (IsSubtitleExt(ext)) subtitles.push_back(name);
    }
    for (const auto& name : subtitles) {
      if (video_stems.count(ToLowerAscii(VideoStem(name)))) continue;
      plan.findings.push_back({"orphan-subtitle", (show.path / name).wstring(),
                               L"no video with this name in the folder", {show.path.wstring()}});
    }
  }
  NoteListErrors(plan.findings, plan.console);
  return plan;
}

}  // namespace organize

namespace organize::detail {

std::optional<MovieTarget> PlanMovieFile(const Options& options, Matcher& matcher, const fs::path& dir,
                                         const std::wstring& file, Plan& plan) {
  const auto raw = FillFromFolder(ParseRaw(file), dir.wstring());
  if (!raw.episodes.empty() || raw.title.empty()) return std::nullopt;  // batch / unreadable: not a movie
  const auto path = (dir / file).wstring();
  const auto title = Strip(raw.title);

  const auto outcome = matcher.Match(title);
  switch (outcome.kind) {
    case MatchOutcome::Kind::Review: {
      Finding f{outcome.candidates.empty() ? "no-match" : "low-match", path,
                L"no episode number and no confident AniList match for '" + title + L"'", {}};
      for (const auto& c : outcome.candidates)
        f.details.push_back(c.media.romaji + L" (" + c.media.format + L") " + Percent(c.score) + L" [AniList " +
                            std::to_wstring(c.media.id) + L"]");
      plan.findings.push_back(std::move(f));
      return std::nullopt;
    }
    case MatchOutcome::Kind::Failed:
      plan.findings.push_back({"lookup-failed", path, L"AniList lookup failed for '" + title + L"'", {}});
      return std::nullopt;
    case MatchOutcome::Kind::Unknown:
      return std::nullopt;
    case MatchOutcome::Kind::Matched:
      break;
  }

  const auto& entry = outcome.entry;
  const auto media = entry.id ? matcher.MediaInfo(*entry.id) : std::nullopt;
  if (!media) {
    plan.findings.push_back({"no-episode", path, L"no episode number, and AniList details for '" + title + L"' are unavailable", {}});
    return std::nullopt;
  }
  const bool one_episode_type = media->format == L"MOVIE" || media->format == L"OVA" ||
                                media->format == L"SPECIAL" || media->format == L"ONA";
  if (!one_episode_type || (media->episodes && *media->episodes > 1)) {
    plan.findings.push_back({"no-episode", path,
                             L"no episode number, but AniList lists '" + media->BestTitle() + L"' as " + media->format + L" with " +
                                 (media->episodes ? std::to_wstring(*media->episodes) : L"?") + L" episodes",
                             {}});
    return std::nullopt;
  }
  if (!entry.title || !entry.year || !entry.season) {
    plan.findings.push_back({"no-episode", path, L"'" + media->BestTitle() + L"' has no year/season on AniList yet", {}});
    return std::nullopt;
  }
  return MovieTarget{MediaFolder(options.root, *entry.year, *entry.season, *entry.title),
                     BuildMovieName(file, matcher.RomajiTitle(*entry.id, *entry.title), dir.wstring())};
}

}  // namespace organize::detail
