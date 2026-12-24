/*
** anontokyo, a fork of Taiga 1.4.1. GPLv3, see src/organize/mover.h.
*/

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "../third_party/doctest.h"

#include <chrono>
#include <fstream>
#include <sstream>

#include <nlohmann/json.hpp>

#include "organize/mover.h"
#include "organize/path_map.h"

namespace fs = std::filesystem;
using namespace organize;

namespace {

// A scratch folder that is removed afterwards.
struct TempDir {
  fs::path path;
  TempDir() {
    path = fs::temp_directory_path() /
           (L"anontokyo_test_" +
            std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

void Touch(const fs::path& file, const std::string& content = "x") {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << content;
}

std::string Read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

}  // namespace

TEST_CASE("PathMap: aliases, case and component boundaries") {
  PathMap map;
  map.AddAlias(L"\\\\NAS\\share\\anime", L"Z:\\anime");

  CHECK(map.Canonical(L"\\\\nas\\share\\anime\\2026\\Fall\\Show\\a.mkv") ==
        fs::path(L"Z:\\anime\\2026\\Fall\\Show\\a.mkv"));
  CHECK(map.Canonical(L"Z:/anime/./x/../y") == fs::path(L"Z:\\anime\\y"));
  // "anime2" must not match the alias "anime".
  CHECK(map.Canonical(L"\\\\NAS\\share\\anime2\\a.mkv") ==
        fs::path(L"\\\\NAS\\share\\anime2\\a.mkv"));
  CHECK(map.Key(L"\\\\NAS\\share\\anime\\A.mkv") == map.Key(L"z:\\ANIME\\a.MKV"));
  CHECK(map.Key(L"Z:\\anime\\a.mkv") != map.Key(L"Z:\\anime\\b.mkv"));
}

TEST_CASE("PlanMoves: statuses") {
  TempDir tmp;
  Touch(tmp.path / "a.mkv");
  Touch(tmp.path / "b.mkv");
  Touch(tmp.path / "taken.mkv");

  const auto plan = PlanMoves({
      {tmp.path / "a.mkv", tmp.path / "dest" / "one.mkv"},  // ready
      {tmp.path / "b.mkv", tmp.path / "dest" / "ONE.mkv"},  // same target, other case
      {tmp.path / "a.mkv", tmp.path / "A.MKV"},             // same file, other case
      {tmp.path / "nope.mkv", tmp.path / "dest" / "x.mkv"},
      {tmp.path / "b.mkv", tmp.path / "taken.mkv"},
  });

  REQUIRE(plan.size() == 5);
  CHECK(plan[0].status == MoveStatus::Ready);
  CHECK(plan[1].status == MoveStatus::DestinationClaimed);
  CHECK(plan[2].status == MoveStatus::Unchanged);
  CHECK(plan[3].status == MoveStatus::MissingSource);
  CHECK(plan[4].status == MoveStatus::DestinationExists);

  // Planning must not touch the disk.
  CHECK(fs::exists(tmp.path / "a.mkv"));
  CHECK_FALSE(fs::exists(tmp.path / "dest"));
}

TEST_CASE("PlanMoves: path aliases make two spellings the same file") {
  TempDir tmp;
  Touch(tmp.path / "real" / "a.mkv");
  PathMap map;
  map.AddAlias(tmp.path / "share", tmp.path / "real");

  const auto plan = PlanMoves(
      {{tmp.path / "share" / "a.mkv", tmp.path / "real" / "a.mkv"}}, &map);
  CHECK(plan[0].status == MoveStatus::Unchanged);
}

TEST_CASE("Apply then undo round trip, including non-ASCII names") {
  TempDir tmp;
  const fs::path src = tmp.path / L"in" / L"[ASW] Sōsō no Frieren - 01 [1080p HEVC x265 10Bit].mkv";
  const fs::path dst = tmp.path / L"2023" / L"Fall" / L"Sousou no Frieren" / src.filename();
  Touch(src, "video");

  UndoLog log(tmp.path / "undo.json");
  const auto plan = PlanMoves({{src, dst}});
  const auto result = ApplyMoves(plan, log);

  CHECK(result.moved == 1);
  CHECK(result.failed == 0);
  CHECK_FALSE(fs::exists(src));
  CHECK(Read(dst) == "video");

  // The log is in the prototype's shape: from = where it is now, to = original.
  const auto json = nlohmann::json::parse(Read(tmp.path / "undo.json"));
  REQUIRE(json.is_array());
  REQUIRE(json.size() == 1);
  CHECK(fs::u8path(json[0]["from"].get<std::string>()) == dst);
  CHECK(fs::u8path(json[0]["to"].get<std::string>()) == src);

  const auto undone = UndoMoves(tmp.path / "undo.json");
  CHECK(undone.restored == 1);
  CHECK(undone.skipped == 0);
  CHECK(Read(src) == "video");
  CHECK_FALSE(fs::exists(dst));
}

TEST_CASE("Apply never overwrites and does not log a failed move") {
  TempDir tmp;
  Touch(tmp.path / "a.mkv", "source");
  UndoLog log(tmp.path / "undo.json");

  // Plan while the destination is free, then something appears there.
  const auto plan = PlanMoves({{tmp.path / "a.mkv", tmp.path / "b.mkv"}});
  REQUIRE(plan[0].status == MoveStatus::Ready);
  Touch(tmp.path / "b.mkv", "someone else's file");

  const auto result = ApplyMoves(plan, log);
  CHECK(result.moved == 0);
  CHECK(result.failed == 1);
  CHECK(Read(tmp.path / "a.mkv") == "source");
  CHECK(Read(tmp.path / "b.mkv") == "someone else's file");
  CHECK(log.size() == 0);
  CHECK(Read(tmp.path / "undo.json") == "[]");
}

TEST_CASE("Apply skips entries that are not ready") {
  TempDir tmp;
  Touch(tmp.path / "a.mkv");
  Touch(tmp.path / "b.mkv");
  UndoLog log(tmp.path / "undo.json");

  const auto plan = PlanMoves({{tmp.path / "a.mkv", tmp.path / "b.mkv"},
                               {tmp.path / "missing.mkv", tmp.path / "c.mkv"}});
  const auto result = ApplyMoves(plan, log);
  CHECK(result.moved == 0);
  CHECK(result.skipped == 2);
  CHECK(fs::exists(tmp.path / "a.mkv"));
}

TEST_CASE("Undo runs in reverse order and refuses to overwrite") {
  TempDir tmp;
  Touch(tmp.path / "a.mkv", "A");
  UndoLog log(tmp.path / "undo.json");

  // a -> b -> c: undoing must go c -> b first, then b -> a.
  ApplyMoves(PlanMoves({{tmp.path / "a.mkv", tmp.path / "b.mkv"}}), log);
  ApplyMoves(PlanMoves({{tmp.path / "b.mkv", tmp.path / "c.mkv"}}), log);
  REQUIRE(fs::exists(tmp.path / "c.mkv"));

  auto undone = UndoMoves(tmp.path / "undo.json");
  CHECK(undone.restored == 2);
  CHECK(Read(tmp.path / "a.mkv") == "A");

  // Undo again: nothing to restore, nothing is clobbered.
  undone = UndoMoves(tmp.path / "undo.json");
  CHECK(undone.restored == 0);
  CHECK(undone.skipped == 2);

}

TEST_CASE("Undo leaves a file alone when its original location is taken") {
  TempDir tmp;
  Touch(tmp.path / "a.mkv", "A");
  UndoLog log(tmp.path / "undo.json");
  ApplyMoves(PlanMoves({{tmp.path / "a.mkv", tmp.path / "b.mkv"}}), log);
  Touch(tmp.path / "a.mkv", "new file at the old path");

  const auto undone = UndoMoves(tmp.path / "undo.json");
  CHECK(undone.restored == 0);
  CHECK(undone.skipped == 1);
  CHECK(Read(tmp.path / "a.mkv") == "new file at the old path");
  CHECK(Read(tmp.path / "b.mkv") == "A");
}

TEST_CASE("Undo reads a log written by the Python prototype") {
  TempDir tmp;
  Touch(tmp.path / "Z" / "2026" / "Fall" / "Show" / "ep1.mkv", "ep");
  const auto original = tmp.path / "Z" / "download" / "ep1.mkv";
  const auto current = tmp.path / "Z" / "2026" / "Fall" / "Show" / "ep1.mkv";

  // json.dump(..., ensure_ascii=False, indent=1)
  nlohmann::json array = nlohmann::json::array();
  array.push_back({{"from", current.u8string()}, {"to", original.u8string()}});
  Touch(tmp.path / "organize_undo.json", array.dump(1, ' ', false));

  const auto undone = UndoMoves(tmp.path / "organize_undo.json");
  CHECK(undone.restored == 1);
  CHECK(Read(original) == "ep");
}

TEST_CASE("Undo reports an unreadable or invalid log") {
  TempDir tmp;
  CHECK(UndoMoves(tmp.path / "missing.json").messages.size() == 1);
  Touch(tmp.path / "bad.json", "{not json");
  CHECK(UndoMoves(tmp.path / "bad.json").messages.size() == 1);
  Touch(tmp.path / "bad2.json", "[{\"from\": 1}]");
  CHECK(UndoMoves(tmp.path / "bad2.json").messages.size() == 1);
}

TEST_CASE("PruneEmptyFolders stops at the boundary and at non-empty folders") {
  TempDir tmp;
  fs::create_directories(tmp.path / "root" / "a" / "b" / "c");
  Touch(tmp.path / "root" / "a" / "keep.txt");

  CHECK(PruneEmptyFolders(tmp.path / "root" / "a" / "b" / "c", tmp.path / "root") == 2);
  CHECK_FALSE(fs::exists(tmp.path / "root" / "a" / "b"));
  CHECK(fs::exists(tmp.path / "root" / "a"));  // has keep.txt

  fs::remove(tmp.path / "root" / "a" / "keep.txt");
  CHECK(PruneEmptyFolders(tmp.path / "root" / "a", tmp.path / "root") == 1);
  CHECK(fs::exists(tmp.path / "root"));  // the boundary itself stays

  // A folder that is not under stop_at is never removed.
  fs::create_directories(tmp.path / "other");
  CHECK(PruneEmptyFolders(tmp.path / "other", tmp.path / "root") == 0);
  CHECK(fs::exists(tmp.path / "other"));
}

TEST_CASE("PruneMovedSources removes only the folders a move emptied") {
  TempDir tmp;
  const auto root = tmp.path / "root";
  Touch(root / "[Grp] Show (Batch)" / "ep1.mkv");
  Touch(root / "[Grp] Show (Batch)" / "ep2.mkv");
  Touch(root / "Other batch" / "a.mkv");
  Touch(root / "Other batch" / "notes.nfo");

  std::wstring error;
  REQUIRE(MoveFileNoOverwrite(root / "[Grp] Show (Batch)" / "ep1.mkv", root / "2026" / "Winter" / "Show" / "ep1.mkv", &error));
  REQUIRE(MoveFileNoOverwrite(root / "[Grp] Show (Batch)" / "ep2.mkv", root / "2026" / "Winter" / "Show" / "ep2.mkv", &error));
  REQUIRE(MoveFileNoOverwrite(root / "Other batch" / "a.mkv", root / "2026" / "Winter" / "Show" / "a.mkv", &error));

  CHECK(PruneMovedSources(root) == 1);
  CHECK_FALSE(fs::exists(root / "[Grp] Show (Batch)"));  // emptied by the moves
  CHECK(fs::exists(root / "Other batch"));                // still holds notes.nfo
  CHECK(fs::exists(root / "2026" / "Winter" / "Show"));   // where the files went
  CHECK(PruneMovedSources(root) == 0);                    // nothing left to look at

  SetPruneEmptyFolders(false);
  Touch(root / "Third" / "x.mkv");
  REQUIRE(MoveFileNoOverwrite(root / "Third" / "x.mkv", root / "2026" / "Winter" / "Show" / "x.mkv", &error));
  CHECK(PruneMovedSources(root) == 0);
  CHECK(fs::exists(root / "Third"));  // switched off: the empty folder stays
  SetPruneEmptyFolders(true);
}
