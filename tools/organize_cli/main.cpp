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

// organize_cli: runs the library workflows headless.
//
//   organize_cli <organize|fix|dedupe|missing|audit> --root <library> --data <dir> [options]
//   organize_cli undo --log <undo.json>
//
// Every command previews by default. --apply moves files (each move is logged
// to the undo log first; nothing is overwritten or deleted).
//   --data <dir>      anilist_cache.json, audit_cache.json, missing_cache.json, anime-relations.txt
//   --undo-log <f>    undo log for --apply (default <data>\<command>_undo.json)
//   --plan <f>        write the plan/report lines to this file
//   --findings <f>    write the Review findings as JSON
//   --live            use the real AniList API (rate-limited) instead of the saved caches
//   --golden          replay mode used by the tests: file-title searches fail like the offline
//                     prototype, folder lookups use the saved search cache; nothing is saved

#include <windows.h>

#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>

#include <nlohmann/json.hpp>

#include "organize/anilist_catalog.h"
#include "organize/catalog.h"
#include "organize/matcher.h"
#include "organize/mover.h"
#include "organize/planner.h"
#include "organize/relations.h"
#include "organize/songs.h"
#include "organize/text.h"

namespace fs = std::filesystem;
using namespace organize;

namespace {

class NullCatalog : public ICatalog {
public:
  std::optional<std::vector<Media>> Search(const std::wstring&, int) override { return std::nullopt; }
  std::optional<Media> ById(int) override { return std::nullopt; }
};

void PrintLines(const std::vector<std::wstring>& lines) {
  std::string out;
  for (const auto& l : lines) out += ToUtf8(l) + "\n";
  fwrite(out.data(), 1, out.size(), stdout);
}

void WriteFile(const fs::path& file, const std::vector<std::wstring>& lines) {
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  for (size_t i = 0; i < lines.size(); ++i) out << (i ? "\n" : "") << ToUtf8(lines[i]);
}

void WriteFindings(const fs::path& file, const std::vector<Finding>& findings) {
  nlohmann::json array = nlohmann::json::array();
  for (const auto& f : findings) {
    nlohmann::json details = nlohmann::json::array();
    for (const auto& d : f.details) details.push_back(ToUtf8(d));
    array.push_back({{"kind", f.kind}, {"path", ToUtf8(f.path)}, {"reason", ToUtf8(f.reason)}, {"details", details}});
  }
  std::ofstream(file, std::ios::binary | std::ios::trunc) << array.dump(1, ' ', false);
}

int Usage() {
  std::fputs("usage: organize_cli <organize|fix|dedupe|missing|audit> --root <library> --data <dir> "
             "[--apply] [--undo-log f] [--plan f] [--findings f] [--golden]\n"
             "       organize_cli undo --log <undo.json>\n", stderr);
  return 2;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) return Usage();
  const std::wstring command = argv[1];
  if (command == L"songs") {  // songs <anilist id> [cache dir]: AnisongDB lookup, as the Songs tab does it
    if (argc < 3) { std::fputs("usage: organize_cli songs <anilist id> [cache dir]\n", stderr); return 2; }
    std::wstring error;
    const auto songs = organize::FetchSongs(_wtoi(argv[2]), argc > 3 ? argv[3] : L"songs-cache", true, &error);
    if (!songs) { std::fputws((L"failed: " + error + L"\n").c_str(), stderr); return 1; }
    for (const auto& song : *songs) {
      const auto line = song.type + L" | " + song.name + L" | " + song.artist + L" | audio=" + organize::FromUtf8(song.audio) + L"\n";
      const auto bytes = organize::ToUtf8(line);
      std::fwrite(bytes.data(), 1, bytes.size(), stdout);
    }
    std::printf("%zu song(s)\n", songs->size());
    return 0;
  }
  if (command == L"lookup") {  // lookup <title>: what AniList returns, with scores
    if (argc < 3) return Usage();
    AniListCatalog live;
    MatchCache none_cache;
    Matcher m(live, none_cache);
    const auto found = m.SearchWithFallback(argv[2]);
    if (!found) { std::fputs("lookup failed\n", stderr); return 1; }
    for (const auto& c : *found)
      std::printf("%3.0f%%  [%d] %s | %s | %d %s | %s\n", c.score * 100, c.media.id, ToUtf8(c.media.romaji).c_str(),
                  ToUtf8(c.media.english).c_str(), c.media.season_year.value_or(0), ToUtf8(c.media.season).c_str(),
                  ToUtf8(c.media.format).c_str());
    return 0;
  }

  std::map<std::wstring, std::wstring> args;
  for (int i = 2; i < argc; ++i) {
    const std::wstring a = argv[i];
    if (a.rfind(L"--", 0) != 0) return Usage();
    if (a == L"--apply" || a == L"--golden" || a == L"--live") args[a] = L"1";
    else if (i + 1 < argc) args[a] = argv[++i];
    else return Usage();
  }

  if (command == L"undo") {
    if (!args.count(L"--log")) return Usage();
    const auto result = UndoMoves(args[L"--log"]);
    PrintLines(result.messages);
    std::printf("Restored %zu, skipped %zu.\n", result.restored, result.skipped);
    return result.skipped ? 1 : 0;
  }

  if (!args.count(L"--root") || !args.count(L"--data")) return Usage();
  const bool apply = args.count(L"--apply") > 0;
  const bool golden = args.count(L"--golden") > 0;
  const fs::path data = args[L"--data"];

  Options options;
  options.root = args[L"--root"];
  options.skip_folders = Options::DefaultSkipFolders();
  options.movie_rule = !golden;  // the prototype has no movie/OVA rule; keep parity in golden mode

  UndoLog undo(args.count(L"--undo-log") ? fs::path(args[L"--undo-log"]) : data / (command + L"_undo.json"));
  if (apply) options.undo = &undo;

  MatchCache cache;
  cache.Load(data / L"anilist_cache.json");
  ReplayCatalog replay;
  replay.LoadSearchCache(data / L"audit_cache.json");
  replay.LoadMediaCache(data / L"missing_cache.json");
  NullCatalog none;
  AniListCatalog live;
  const bool use_live = args.count(L"--live") > 0;
  ICatalog& matcher_catalog = golden ? static_cast<ICatalog&>(none)
                                     : use_live ? static_cast<ICatalog&>(live) : static_cast<ICatalog&>(replay);
  ICatalog& lookup_catalog = use_live ? static_cast<ICatalog&>(live) : static_cast<ICatalog&>(replay);
  Matcher matcher(matcher_catalog, cache);
  const auto relations = Relations::Load((data / L"anime-relations.txt").wstring());

  std::vector<Finding> findings;
  std::vector<std::wstring> plan_lines;
  if (command == L"organize") {
    auto plan = PlanOrganize(options, matcher, relations);
    PrintLines(plan.console);
    findings = plan.findings;
    for (const auto& item : plan.items) plan_lines.push_back(item.move.from.wstring() + L" -> " + item.move.to.wstring());
  } else if (command == L"fix") {
    auto plan = PlanFix(options, matcher, lookup_catalog, relations);
    PrintLines(plan.console);
    findings = plan.findings;
    plan_lines = plan.log;
  } else if (command == L"dedupe") {
    auto plan = PlanDedupe(options);
    PrintLines(plan.console);
    findings = plan.findings;
  } else if (command == L"missing" || command == L"audit") {
    auto report = command == L"missing" ? RunMissing(options, lookup_catalog, relations) : RunAudit(options, lookup_catalog, relations);
    PrintLines(report.console);
    findings = report.findings;
    plan_lines = report.lines;
  } else {
    return Usage();
  }

  if (!golden && (apply || use_live)) cache.Save(data / L"anilist_cache.json");
  if (args.count(L"--plan")) WriteFile(args[L"--plan"], plan_lines);
  if (args.count(L"--findings")) WriteFindings(args[L"--findings"], findings);
  if (apply) std::printf("Undo log: %s\n", ToUtf8(undo.file().wstring()).c_str());
  return 0;
}
