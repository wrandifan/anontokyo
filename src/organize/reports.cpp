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

// missing.py and audit.py (read-only)

#include <algorithm>
#include <regex>

#include "organize/internal.h"
#include "organize/parse.h"
#include "organize/planner.h"
#include "organize/text.h"

namespace organize {

using namespace detail;

namespace {

std::wstring Ranges(std::vector<int> nums) {
  std::sort(nums.begin(), nums.end());
  std::vector<std::pair<int, int>> out;
  for (const int n : nums) {
    if (out.empty() || n != out.back().second + 1) out.emplace_back(n, n);
    else out.back().second = n;
  }
  std::wstring text;
  for (size_t i = 0; i < out.size(); ++i) {
    if (i) text += L", ";
    text += std::to_wstring(out[i].first);
    if (out[i].first != out[i].second) text += L"-" + std::to_wstring(out[i].second);
  }
  return text;
}

std::wstring OrNone(const std::wstring& s) { return s.empty() ? L"None" : s; }
std::wstring YearText(const Media& m) { return m.season_year ? std::to_wstring(*m.season_year) : L"None"; }

}  // namespace

Report RunMissing(const Options& options, ICatalog& catalog, const Relations& relations) {
  Report report;
  const auto& base = options.root;
  ForgetListErrors();
  const auto shows = ListShows(base);
  std::map<std::wstring, std::vector<std::wstring>> results;

  report.console.push_back(L"Checking " + std::to_wstring(shows.size()) + L" show folders...");
  int index = 0;
  for (const auto& show : shows) {
    const auto& path = show.path;
    report.console.push_back(L"[" + std::to_wstring(++index) + L"/" + std::to_wstring(shows.size()) + L"] " +
                             show.year + L"/" + show.season + L"/" + show.name);
    const auto [best, score] = LookupFolder(catalog, show.name);
    if (!best || score < kFolderMatchMin) {
      results[L"Could not identify folder on AniList (skipped)"].push_back(path.wstring());
      continue;
    }
    const auto info = catalog.ById(best->id).value_or(Media{});

    std::set<int> have;
    int ignored = 0;
    Walk(path, options, true, [&](const WalkEntry& e) {
      for (const auto& f : e.files) {
        if (!IsVideoExt(SplitExt(f).second) || IsExtra(f)) continue;
        const auto parsed = ParseFilename(f, e.root.wstring());
        if (!parsed.episode || !*parsed.episode) continue;
        if (relations.Redirect(best->id, *parsed.episode).first != best->id) { ++ignored; continue; }
        have.insert(*parsed.episode);
      }
    });

    const auto total = info.episodes;
    int expected;
    std::wstring basis;
    if (total && *total) {
      expected = *total;
      basis = std::to_wstring(*total) + L" episodes";
    } else if (info.next_airing_episode) {
      expected = *info.next_airing_episode - 1;
      basis = std::to_wstring(expected) + L" aired so far";
    } else {
      expected = have.empty() ? 0 : *have.rbegin();
      basis = L"episode count unknown (gaps below your highest only)";
    }

    if (have.empty()) {
      results[L"No numbered episodes found"].push_back(path.wstring() + L"  (" + basis + L")");
      continue;
    }
    std::vector<int> missing, extra;
    for (int n = 1; n <= expected; ++n) if (!have.count(n)) missing.push_back(n);
    for (const int n : have) if (total && *total && n > *total) extra.push_back(n);

    const auto note = ignored ? L"  [" + std::to_wstring(ignored) + L" later-season file(s) not counted]" : L"";
    if (!missing.empty()) {
      const auto tag = info.status == L"RELEASING" ? L"airing" : L"complete run";
      results[L"Missing episodes"].push_back(path.wstring() + L"\n      have " + std::to_wstring(have.size()) + L"/" +
                                             std::to_wstring(expected) + L" (" + basis + L", " + tag + L"); missing: " +
                                             Ranges(missing) + note);
      report.findings.push_back({"missing-episodes", path.wstring(), L"missing: " + Ranges(missing), {}});
    }
    if (!extra.empty()) {
      results[L"Episode numbers above the episode count"].push_back(
          path.wstring() + L"\n      " + Ranges(extra) + L" but AniList says " + std::to_wstring(*total));
      report.findings.push_back({"over-count", path.wstring(), Ranges(extra) + L" but AniList says " + std::to_wstring(*total), {}});
    }
    if (missing.empty() && extra.empty())
      results[L"Complete"].push_back(path.wstring() + L"  (" + std::to_wstring(have.size()) + L"/" + std::to_wstring(expected) + L")");
  }

  const std::vector<std::wstring> order{L"Missing episodes", L"Episode numbers above the episode count",
                                        L"No numbered episodes found",
                                        L"Could not identify folder on AniList (skipped)", L"Complete"};
  report.lines.push_back(L"Missing-episode check of " + base.wstring() + L": " + std::to_wstring(shows.size()) + L" show folders");
  report.lines.push_back(L"");
  for (const auto& cat : order) {
    const auto it = results.find(cat);
    if (it == results.end() || it->second.empty()) continue;
    report.lines.push_back(L"== " + cat + L" (" + std::to_wstring(it->second.size()) + L") ==");
    for (const auto& x : it->second) report.lines.push_back(L"  " + x);
    report.lines.push_back(L"");
    report.summary[cat] = static_cast<int>(it->second.size());
  }
  report.console.push_back(L"\nSummary:");
  for (const auto& cat : order) {
    const auto it = results.find(cat);
    if (it == results.end() || it->second.empty()) continue;
    auto n = std::to_wstring(it->second.size());
    n.insert(0, n.size() < 4 ? 4 - n.size() : 0, L' ');
    report.console.push_back(L"  " + n + L"  " + cat);
  }
  NoteListErrors(report.findings, report.console);
  return report;
}

////////////////////////////////////////////////////////////////////////////////

Report RunAudit(const Options& options, ICatalog& catalog, const Relations& relations) {
  Report report;
  const auto& base = options.root;
  constexpr double kFileMatchMin = 0.50;
  static const std::wregex format_re(L"(\\[[^\\]]+\\] )?.+ - \\d{1,3}(v\\d+)?( \\[[^\\]]*\\])*\\.[A-Za-z0-9]+");

  std::map<std::wstring, std::vector<std::wstring>> findings;
  std::vector<std::pair<int, std::vector<std::wstring>>> by_id;  // insertion order
  ForgetListErrors();
  const auto shows = ListShows(base);

  const auto capped = [](const std::vector<std::wstring>& items, size_t limit) {
    std::wstring text;
    for (size_t i = 0; i < std::min(items.size(), limit); ++i) text += L"\n      " + items[i];
    if (items.size() > limit) text += L"\n      ... +" + std::to_wstring(items.size() - limit) + L" more";
    return text;
  };

  report.console.push_back(L"Auditing " + std::to_wstring(shows.size()) + L" show folders...");
  int index = 0;
  for (const auto& show : shows) {
    const auto& path = show.path;
    report.console.push_back(L"[" + std::to_wstring(++index) + L"/" + std::to_wstring(shows.size()) + L"] " +
                             show.year + L"/" + show.season + L"/" + show.name);
    const auto [best, score] = LookupFolder(catalog, show.name);

    std::vector<std::pair<fs::path, std::wstring>> vids;  // every video, no pruning
    Walk(path, options, false, [&](const WalkEntry& e) {
      for (const auto& f : e.files) if (IsVideoExt(SplitExt(f).second)) vids.emplace_back(e.root, f);
    });

    if (!best) {
      findings[L"Could not reach AniList / no result"].push_back(path.wstring());
      continue;
    }
    const bool confident = score >= kFolderMatchMin;
    if (!confident) {
      const auto guess = best->english.empty() ? best->romaji : best->english;
      findings[L"Folder name does not match any AniList title"].push_back(
          path.wstring() + L"\n      closest: " + guess + L" (" + YearText(*best) + L" " + OrNone(best->season) +
          L"), match " + Percent(score));
    } else {
      auto it = std::find_if(by_id.begin(), by_id.end(), [&](const auto& p) { return p.first == best->id; });
      if (it == by_id.end()) by_id.push_back({best->id, {path.wstring()}});
      else it->second.push_back(path.wstring());
      if (best->season_year && !best->season.empty() &&
          (std::to_wstring(*best->season_year) != show.year || Capitalize(best->season) != show.season)) {
        const auto y = std::to_wstring(*best->season_year);
        const auto s = Capitalize(best->season);
        findings[L"Folder is under the wrong year/season"].push_back(
            path.wstring() + L"\n      AniList: " + y + L" " + s + L"  ->  should be " + y + L"\\" + s + L"\\");
      }
    }

    std::vector<std::wstring> bad_names, odd_titles, over_eps;
    for (const auto& [root, f] : vids) {
      const auto rel = RelPath(root / f, path);
      if (IsExtra(f)) continue;
      if (!std::regex_match(f, format_re)) bad_names.push_back(rel);
      const auto parsed = ParseFilename(f, root.wstring());
      if (confident && !parsed.title.empty()) {
        const double s = Similarity(parsed.title, *best);
        if (s < kFileMatchMin)
          odd_titles.push_back(rel + L"   (title '" + parsed.title + L"', " + Percent(s) + L" match)");
      }
      if (confident && parsed.episode && *parsed.episode && best->episodes && *best->episodes &&
          *parsed.episode > *best->episodes) {
        const auto [new_id, new_ep] = relations.Redirect(best->id, *parsed.episode);
        const auto hint = new_id != best->id ? L" -> relation rule says AniList " + std::to_wstring(new_id) +
                                                    L" ep " + std::to_wstring(new_ep)
                                              : L"";
        over_eps.push_back(rel + L"   (ep " + std::to_wstring(*parsed.episode) + L" > " +
                           std::to_wstring(*best->episodes) + L" episodes" + hint + L")");
      }
    }
    if (!odd_titles.empty())
      findings[L"Files that look like a different show"].push_back(path.wstring() + capped(odd_titles, 10));
    if (!over_eps.empty())
      findings[L"Episode number beyond the show's episode count"].push_back(path.wstring() + capped(over_eps, 10));
    if (!bad_names.empty())
      findings[L"File names not in the standard format"].push_back(
          path.wstring() + L"  (" + std::to_wstring(bad_names.size()) + L" of " + std::to_wstring(vids.size()) +
          L" videos)" + capped(bad_names, 3));
  }

  for (const auto& [id, paths] : by_id) {
    if (paths.size() < 2) continue;
    std::wstring text = L"AniList " + std::to_wstring(id) + L":";
    for (const auto& p : paths) text += L"\n      " + p;
    findings[L"Same show in more than one folder"].push_back(text);
  }

  const auto unknown_path = base / L"Unknown";
  std::error_code ec;
  if (fs::is_directory(unknown_path, ec)) {
    std::vector<std::wstring> names;
    for (const auto& e : ListDir(unknown_path)) if (e.is_directory(ec)) names.push_back(e.path().filename().wstring());
    std::sort(names.begin(), names.end());
    for (const auto& name : names) {
      const auto p = unknown_path / name;
      const auto [best, score] = LookupFolder(catalog, name);
      if (best && score >= 0.75) {
        findings[L"Unknown/ folders AniList can now identify"].push_back(
            p.wstring() + L"\n      -> " + (best->english.empty() ? best->romaji : best->english) + L" (" +
            YearText(*best) + L" " + OrNone(best->season) + L"), match " + Percent(score));
      } else {
        findings[L"Unknown/ folders still unidentified"].push_back(p.wstring());
      }
    }
  }

  report.lines.push_back(L"Audit of " + base.wstring() + L": " + std::to_wstring(shows.size()) + L" show folders checked");
  report.lines.push_back(L"");
  for (const auto& [cat, items] : findings) {
    report.lines.push_back(L"== " + cat + L" (" + std::to_wstring(items.size()) + L") ==");
    for (const auto& item : items) {
      report.lines.push_back(L"  " + item);
      report.findings.push_back({"audit", item.substr(0, item.find(L'\n')), cat, {}});
    }
    report.lines.push_back(L"");
    report.summary[cat] = static_cast<int>(items.size());
  }
  if (findings.empty()) report.lines.push_back(L"No problems found.");

  report.console.push_back(L"\nSummary:");
  for (const auto& [cat, items] : findings) {
    auto n = std::to_wstring(items.size());
    n.insert(0, n.size() < 4 ? 4 - n.size() : 0, L' ');
    report.console.push_back(L"  " + n + L"  " + cat);
  }
  NoteListErrors(report.findings, report.console);
  return report;
}

}  // namespace organize
