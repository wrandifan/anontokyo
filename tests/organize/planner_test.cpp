/*
** anontokyo, a fork of Taiga 1.4.1. GPLv3, see src/organize/planner.h.
**
** Matcher, relations and planner tests: temp folders and a fake AniList.
*/

#include "../third_party/doctest.h"

#include <chrono>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "organize/catalog.h"
#include "organize/internal.h"
#include "organize/matcher.h"
#include "organize/planner.h"
#include "organize/relations.h"
#include "organize/text.h"

namespace fs = std::filesystem;
using namespace organize;

namespace {

struct TempDir {
  fs::path path;
  TempDir() {
    path = fs::temp_directory_path() /
           (L"anontokyo_plan_" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(path);
  }
  ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
};

void Touch(const fs::path& f) {
  fs::create_directories(f.parent_path());
  std::ofstream(f, std::ios::binary) << "x";
}

Media MakeMedia(int id, const wchar_t* romaji, int year, const wchar_t* season, const wchar_t* format = L"TV",
                int episodes = 12) {
  Media m;
  m.id = id; m.romaji = romaji; m.season_year = year; m.season = season; m.format = format; m.episodes = episodes;
  m.status = L"FINISHED";
  return m;
}

// A fake AniList: exact search terms -> results.
class FakeCatalog : public ICatalog {
public:
  std::map<std::wstring, std::vector<Media>> searches;
  std::map<int, Media> media;
  std::vector<std::wstring> queries;
  bool fail = false;

  void Add(const Media& m, std::initializer_list<const wchar_t*> terms) {
    media[m.id] = m;
    for (const auto* t : terms) searches[t].push_back(m);
  }
  std::optional<std::vector<Media>> Search(const std::wstring& term, int) override {
    queries.push_back(term);
    if (fail) return std::nullopt;
    const auto it = searches.find(term);
    return it == searches.end() ? std::vector<Media>{} : it->second;
  }
  std::optional<Media> ById(int id) override {
    const auto it = media.find(id);
    if (it == media.end()) return std::nullopt;
    return it->second;
  }
};

Options OptionsFor(const fs::path& root) {
  Options o;
  o.root = root;
  o.skip_folders = Options::DefaultSkipFolders();
  return o;
}

}  // namespace

TEST_CASE("Relations: parse and redirect") {
  const auto rel = Relations::Parse(
      L"- 1|2|100:1-12 -> 1|2|200:13-24\n"
      L"- 1|2|300:171-? -> 1|2|400:1-?\n"
      L"- ?|?|~:1 -> ?|?|~:1\n"          // no AniList id: ignored
      L"- 1|2|500:5 -> 1|2|~:5!\n"       // "!" also valid against the destination
      L"garbage line\n");
  CHECK(rel.Redirect(100, 5) == std::make_pair(200, 17));
  CHECK(rel.Redirect(100, 13) == std::make_pair(100, 13));  // outside the range
  CHECK(rel.Redirect(300, 171) == std::make_pair(400, 1));
  CHECK(rel.Redirect(300, 190) == std::make_pair(400, 20));  // open-ended source range
  CHECK(rel.Redirect(999, 1) == std::make_pair(999, 1));
  CHECK(rel.Redirect(500, 5) == std::make_pair(500, 5));     // identity mapping is skipped
}

TEST_CASE("Matcher: search variants") {
  const auto v = SearchVariants(L"Kono Subarashii Sekai ni Shukufuku wo dewa Ii");
  REQUIRE(v.size() >= 3);
  CHECK(v[0] == L"Kono Subarashii Sekai ni Shukufuku wo dewa Ii");
  CHECK(v[1] == L"Kono Subarashii Sekai ni Shukufuku wo de wa Ii");  // respelled
  CHECK(v.back() == L"Kono");                                         // shortened to one word
}

TEST_CASE("Matcher: auto-accept, review, unknown and failure") {
  FakeCatalog catalog;
  catalog.Add(MakeMedia(154587, L"Sousou no Frieren", 2023, L"FALL"), {L"Sousou no Frieren"});
  catalog.Add(MakeMedia(7, L"Completely Different Show", 2020, L"WINTER"), {L"Frieren Something Else"});
  MatchCache cache;
  Matcher matcher(catalog, cache);

  auto m = matcher.Match(L"Sousou no Frieren");
  CHECK(m.kind == MatchOutcome::Kind::Matched);
  CHECK(m.entry.id == 154587);
  CHECK(*m.entry.title == L"Sousou no Frieren");
  CHECK(cache.Find(L"Sousou no Frieren") != nullptr);  // cached for next time

  catalog.queries.clear();
  CHECK(matcher.Match(L"Sousou no Frieren").kind == MatchOutcome::Kind::Matched);
  CHECK(catalog.queries.empty());  // served from the cache

  m = matcher.Match(L"Frieren Something Else");
  CHECK(m.kind == MatchOutcome::Kind::Review);  // below 0.85: never decided silently
  CHECK(!m.candidates.empty());
  CHECK(cache.Find(L"Frieren Something Else") == nullptr);  // Skip/Review is not cached

  matcher.DecideUnknown(L"Frieren Something Else");
  CHECK(matcher.Match(L"Frieren Something Else").kind == MatchOutcome::Kind::Unknown);  // Unknown is a cached decision

  catalog.fail = true;  // network error is never "no match"
  CHECK(matcher.Match(L"Some Other Title").kind == MatchOutcome::Kind::Failed);
  CHECK(cache.Find(L"Some Other Title") == nullptr);
}

TEST_CASE("Similarity: truncated long titles match by prefix") {
  Media m = MakeMedia(1, L"Tensei shitara Slime Datta Ken: Kono Subarashii Sekai ni Shukufuku wo Meguru Isekai Monogatari", 2020, L"WINTER");
  CHECK(Similarity(L"Tensei shitara Slime Datta Ken Kono Subarashii Sekai ni", m) == 1.0);
  CHECK(Similarity(L"Totally unrelated text", m) < 0.5);
}

TEST_CASE("Organize: new file goes to Year\\Season\\Show with the standard name; subtitle follows") {
  TempDir tmp;
  const auto root = tmp.path / L"anime";
  Touch(root / L"[ASW] Sousou no Frieren - 12v2 [1080p HEVC x265 10Bit][AAC][ABCD1234].mkv");
  Touch(root / L"[ASW] Sousou no Frieren - 12v2 [1080p HEVC x265 10Bit][AAC][ABCD1234].ja.srt");

  FakeCatalog catalog;
  catalog.Add(MakeMedia(154587, L"Sousou no Frieren", 2023, L"FALL"), {L"Sousou no Frieren"});
  MatchCache cache;
  Matcher matcher(catalog, cache);

  const auto plan = PlanOrganize(OptionsFor(root), matcher, Relations{});
  REQUIRE(plan.items.size() == 2);
  const auto folder = root / L"2023" / L"Fall" / L"Sousou no Frieren";
  CHECK(plan.items[0].move.to == folder / L"[ASW] Sousou no Frieren - 12v2 [1080p HEVC x265 10Bit][AAC].mkv");
  CHECK(plan.items[1].move.to == folder / L"[ASW] Sousou no Frieren - 12v2 [1080p HEVC x265 10Bit][AAC].ja.srt");
  CHECK(fs::exists(plan.items[0].move.from));  // preview: nothing moved
}

TEST_CASE("Organize: apply then undo restores everything") {
  TempDir tmp;
  const auto root = tmp.path / L"anime";
  const auto src = root / L"[ASW] Sousou no Frieren - 05 [1080p].mkv";
  Touch(src);
  FakeCatalog catalog;
  catalog.Add(MakeMedia(154587, L"Sousou no Frieren", 2023, L"FALL"), {L"Sousou no Frieren"});
  MatchCache cache;
  Matcher matcher(catalog, cache);

  UndoLog log(tmp.path / "undo.json");
  auto options = OptionsFor(root);
  options.undo = &log;
  const auto plan = PlanOrganize(options, matcher, Relations{});
  REQUIRE(plan.items.size() == 1);
  CHECK_FALSE(fs::exists(src));
  CHECK(fs::exists(plan.items[0].move.to));

  const auto undone = UndoMoves(tmp.path / "undo.json");
  CHECK(undone.restored == 1);
  CHECK(fs::exists(src));
}

TEST_CASE("Organize: questionable match and lookup failure go to Review, file untouched") {
  TempDir tmp;
  const auto root = tmp.path / L"anime";
  Touch(root / L"[Grp] Frieren Something Else - 01.mkv");
  Touch(root / L"[Grp] Nothing Known - 01.mkv");

  FakeCatalog catalog;
  catalog.Add(MakeMedia(7, L"Completely Different Show", 2020, L"WINTER"), {L"Frieren Something Else"});
  MatchCache cache;
  Matcher matcher(catalog, cache);

  const auto plan = PlanOrganize(OptionsFor(root), matcher, Relations{});
  CHECK(plan.items.empty());
  REQUIRE(plan.findings.size() == 2);
  CHECK(plan.findings[0].kind == "low-match");
  CHECK_FALSE(plan.findings[0].details.empty());
  CHECK(plan.findings[1].kind == "no-match");

  catalog.fail = true;
  Matcher failing(catalog, cache);
  Touch(root / L"[Grp] Third Show - 01.mkv");
  const auto plan2 = PlanOrganize(OptionsFor(root), failing, Relations{});
  bool saw_failure = false;
  for (const auto& f : plan2.findings) saw_failure |= f.kind == "lookup-failed";
  CHECK(saw_failure);  // a network error must not send files to the Unknown folder
  CHECK(plan2.items.empty());
}

TEST_CASE("Organize: anime-relations redirect uses the target season and episode") {
  TempDir tmp;
  const auto root = tmp.path / L"anime";
  Touch(root / L"[Grp] Show - 14 [1080p].mkv");
  FakeCatalog catalog;
  catalog.Add(MakeMedia(100, L"Show", 2010, L"WINTER"), {L"Show"});
  catalog.Add(MakeMedia(200, L"Show 2nd Season", 2011, L"SPRING"), {});
  MatchCache cache;
  Matcher matcher(catalog, cache);

  const auto plan = PlanOrganize(OptionsFor(root), matcher, Relations::Parse(L"- ?|?|100:13-24 -> ?|?|200:1-12\n"));
  REQUIRE(plan.items.size() == 1);
  CHECK(plan.items[0].move.to == root / L"2011" / L"Spring" / L"Show 2nd Season" / L"[Grp] Show 2nd Season - 02 [1080p].mkv");
}

TEST_CASE("Organize: extras keep their name and go to their show's folder") {
  TempDir tmp;
  const auto root = tmp.path / L"anime";
  Touch(root / L"[Judas] Frieren - NCOP1 [BD 1080p].mkv");
  FakeCatalog catalog;
  catalog.Add(MakeMedia(154587, L"Frieren", 2023, L"FALL"), {L"Frieren"});
  MatchCache cache;
  Matcher matcher(catalog, cache);

  const auto plan = PlanOrganize(OptionsFor(root), matcher, Relations{});
  REQUIRE(plan.items.size() == 1);
  CHECK(plan.items[0].move.to == root / L"2023" / L"Fall" / L"Frieren" / L"[Judas] Frieren - NCOP1 [BD 1080p].mkv");
}

TEST_CASE("Movie/OVA rule: one-episode entry is named without an episode; multi-episode goes to Review") {
  TempDir tmp;
  const auto root = tmp.path / L"anime";
  Touch(root / L"[Grp] Some Movie Title [BD 1080p HEVC].mkv");
  Touch(root / L"[Grp] Long Running Show [1080p].mkv");  // no episode number, but a 24-episode TV entry

  FakeCatalog catalog;
  catalog.Add(MakeMedia(11, L"Some Movie Title", 2016, L"SUMMER", L"MOVIE", 1), {L"Some Movie Title"});
  catalog.Add(MakeMedia(22, L"Long Running Show", 2018, L"FALL", L"TV", 24), {L"Long Running Show"});
  MatchCache cache;
  Matcher matcher(catalog, cache);

  const auto plan = PlanOrganize(OptionsFor(root), matcher, Relations{});
  REQUIRE(plan.items.size() == 1);
  CHECK(plan.items[0].move.to == root / L"2016" / L"Summer" / L"Some Movie Title" /
                                     L"[Grp] Some Movie Title [1080p HEVC].mkv");  // source tags such as BD are dropped
  REQUIRE(plan.findings.size() == 1);
  CHECK(plan.findings[0].kind == "no-episode");

  auto off = OptionsFor(root);
  off.movie_rule = false;  // the prototype's behavior: leave it
  Matcher matcher2(catalog, cache);
  CHECK(PlanOrganize(off, matcher2, Relations{}).items.empty());
}

TEST_CASE("Dedupe: preference order, unlisted groups and versions") {
  TempDir tmp;
  const auto root = tmp.path / L"anime";
  const auto show = root / L"2023" / L"Fall" / L"Show";
  Touch(show / L"[ASW] Show - 01 [1080p].mkv");
  Touch(show / L"[SubsPlease] Show - 01 [1080p].mkv");
  Touch(show / L"[SubsPlease] Show - 01 [1080p].ja.srt");       // follows its video
  Touch(show / L"[ASW] Show - 02 [1080p].mkv");
  Touch(show / L"[Judas] Show - 02.mkv");                        // unlisted group: left for the user
  Touch(show / L"[ASW] Show - 03v2 [1080p].mkv");
  Touch(show / L"[ASW] Show - 03 [1080p].mkv");                  // higher version wins

  // spread the write times over days, like weekly releases (same-minute files would look like a batch)
  int day = 0;
  for (const auto& e : fs::directory_iterator(show)) fs::last_write_time(e.path(), fs::file_time_type::clock::now() - std::chrono::hours(24 * ++day));

  const auto plan = PlanDedupe(OptionsFor(root));
  std::set<std::wstring> moved;
  for (const auto& item : plan.items) moved.insert(item.move.from.filename().wstring());
  CHECK(moved == std::set<std::wstring>{L"[SubsPlease] Show - 01 [1080p].mkv", L"[SubsPlease] Show - 01 [1080p].ja.srt",
                                        L"[ASW] Show - 03 [1080p].mkv"});
  for (const auto& item : plan.items) CHECK(item.move.to.parent_path().filename() == L"Duplicates");
  REQUIRE(plan.findings.size() == 1);
  CHECK(plan.findings[0].kind == "duplicate-unresolved");
}

TEST_CASE("Dedupe: a batch copy is always kept and the weekly copy is parked and marked") {
  TempDir tmp;
  const auto root = tmp.path / L"anime";
  const auto show = root / L"2023" / L"Fall" / L"Show";
  int day = 0;
  for (int ep = 1; ep <= 3; ++ep) {
    const auto weekly = show / (L"[ASW] Show - 0" + std::to_wstring(ep) + L" [1080p].mkv");
    Touch(weekly);
    fs::last_write_time(weekly, fs::file_time_type::clock::now() - std::chrono::hours(24 * (++day) * 7));
    Touch(show / (L"[Judas] Show - 0" + std::to_wstring(ep) + L".mkv"));  // all written within seconds
  }
  const auto plan = PlanDedupe(OptionsFor(root));
  REQUIRE(plan.items.size() == 3);
  for (const auto& item : plan.items) CHECK(item.move.from.filename().wstring().rfind(L"[ASW]", 0) == 0);
  CHECK(plan.findings.empty());
}

TEST_CASE("Fix: show folder is renamed to AniList's romaji title and files get the standard name") {
  TempDir tmp;
  const auto root = tmp.path / L"anime";
  Touch(root / L"2023" / L"Fall" / L"Frieren Beyond Journeys End" / L"[ASW] Sousou no Frieren - 01 [1080p].mkv");

  FakeCatalog catalog;
  auto frieren = MakeMedia(154587, L"Sousou no Frieren", 2023, L"FALL");
  frieren.english = L"Frieren: Beyond Journey's End";
  frieren.synonyms = {L"Frieren Beyond Journeys End"};
  catalog.Add(frieren, {L"Frieren Beyond Journeys End", L"Sousou no Frieren"});
  MatchCache cache;
  Matcher matcher(catalog, cache);

  UndoLog log(tmp.path / "undo.json");
  auto options = OptionsFor(root);
  options.undo = &log;
  const auto plan = PlanFix(options, matcher, catalog, Relations{});
  CHECK(plan.counts.at("folder") == 1);
  CHECK(fs::exists(root / L"2023" / L"Fall" / L"Sousou no Frieren" / L"[ASW] Sousou no Frieren - 01 [1080p].mkv"));
  CHECK_FALSE(fs::exists(root / L"2023" / L"Fall" / L"Frieren Beyond Journeys End"));

  const auto undone = UndoMoves(tmp.path / "undo.json");
  CHECK(undone.restored >= 1);
  CHECK(fs::exists(root / L"2023" / L"Fall" / L"Frieren Beyond Journeys End" / L"[ASW] Sousou no Frieren - 01 [1080p].mkv"));
}

TEST_CASE("MoveSink: a log that cannot be written keeps the earlier records and stops the run") {
  TempDir tmp;
  Touch(tmp.path / "a.mkv");
  Touch(tmp.path / "b.mkv");
  Touch(tmp.path / "c.mkv");
  UndoLog log(tmp.path / "undo.json");
  Plan plan;
  detail::MoveSink sink(plan, &log);
  REQUIRE(sink.Move(tmp.path / "a.mkv", tmp.path / "out" / "a.mkv", "move") == detail::MoveSink::Result::Done);

  fs::create_directories(tmp.path / "undo.json.tmp");  // the log can no longer be written
  CHECK(sink.Move(tmp.path / "b.mkv", tmp.path / "out" / "b.mkv", "move") == detail::MoveSink::Result::Failed);
  CHECK(plan.stopped);
  CHECK(log.size() == 1);
  std::vector<Move> entries;
  std::wstring error;
  REQUIRE(UndoLog::Load(tmp.path / "undo.json", &entries, &error));
  CHECK(entries.size() == 1);

  fs::remove(tmp.path / "undo.json.tmp");
  CHECK(sink.Move(tmp.path / "c.mkv", tmp.path / "out" / "c.mkv", "move") == detail::MoveSink::Result::Failed);
  CHECK(fs::exists(tmp.path / "b.mkv"));
  CHECK(fs::exists(tmp.path / "c.mkv"));
}

TEST_CASE("FolderName: never empty, a device name or ending in a dot or space") {
  CHECK(FolderName(L"") == L"Untitled");
  CHECK(FolderName(L"???") == L"Untitled");
  CHECK(FolderName(L"..") == L"Untitled");
  CHECK(FolderName(L"CON") == L"CON_");
  CHECK(FolderName(L"lpt1") == L"lpt1_");
  CHECK(FolderName(L"Nul.") == L"Nul_");
  CHECK(FolderName(L"Conan") == L"Conan");
  CHECK(FolderName(L"Show. . ") == L"Show");
}

TEST_CASE("Matcher: a later season never takes a title without that season") {
  FakeCatalog catalog;
  catalog.Add(MakeMedia(1, L"Mahouka Koukou no Rettousei", 2014, L"SPRING"), {L"Mahouka Koukou no Rettousei Season 2"});
  MatchCache cache;
  Matcher matcher(catalog, cache);
  CHECK(matcher.Match(L"Mahouka Koukou no Rettousei Season 2").kind == MatchOutcome::Kind::Review);

  // Two shows that both start with a long guess: nothing to choose between them.
  const std::wstring guess = L"Tensei shitara Slime Datta Ken Kono Subarashii Sekai ni";
  catalog.Add(MakeMedia(2, (guess + L" Alpha").c_str(), 2020, L"WINTER"), {guess.c_str()});
  catalog.Add(MakeMedia(3, (guess + L" Beta").c_str(), 2021, L"WINTER"), {guess.c_str()});
  CHECK(matcher.Match(guess).kind == MatchOutcome::Kind::Review);
}

TEST_CASE("Organize: a subtitle stays when its video is not moved") {
  TempDir tmp;
  const auto root = tmp.path / L"anime";
  Touch(root / L"[Grp] Show - 01.mkv");
  Touch(root / L"[Grp] Show - 01.ja.srt");
  Touch(root / L"2023" / L"Fall" / L"Show" / L"[Grp] Show - 01.mkv");  // the video's destination is taken
  FakeCatalog catalog;
  catalog.Add(MakeMedia(5, L"Show", 2023, L"FALL"), {L"Show"});
  MatchCache cache;
  Matcher matcher(catalog, cache);
  CHECK(PlanOrganize(OptionsFor(root), matcher, Relations{}).items.empty());
}

TEST_CASE("Dedupe: equal numbers of different seasons or an OVA are not duplicates") {
  TempDir tmp;
  const auto root = tmp.path / L"anime";
  const auto show = root / L"2023" / L"Fall" / L"Show";
  Touch(show / L"[ASW] Show - 01 [1080p].mkv");
  Touch(show / L"[SubsPlease] Show S2 - 01 [1080p].mkv");
  Touch(show / L"[SubsPlease] Show OVA - 01 [1080p].mkv");
  const auto plan = PlanDedupe(OptionsFor(root));
  CHECK(plan.items.empty());
  CHECK(plan.findings.empty());
}

TEST_CASE("MatchCache: saving keeps what another writer added and skips unchanged files") {
  TempDir tmp;
  const auto file = tmp.path / "cache.json";
  MatchCache first, second;
  first.SetRomaji(1, L"One");
  second.SetRomaji(2, L"Two");
  REQUIRE(first.Save(file));
  REQUIRE(second.Save(file));
  MatchCache read;
  REQUIRE(read.Load(file));
  CHECK(read.FindRomaji(1).has_value());
  CHECK(read.FindRomaji(2).has_value());

  const auto stamp = fs::file_time_type::clock::now() - std::chrono::hours(24);
  fs::last_write_time(file, stamp);
  REQUIRE(read.Save(file));
  CHECK(fs::last_write_time(file) == stamp);

  std::ofstream(file, std::ios::binary | std::ios::trunc) << "{\"id:x\": [], \"romaji:99999999999999\": \"a\"}";
  MatchCache corrupt;
  CHECK(corrupt.Load(file));
}
