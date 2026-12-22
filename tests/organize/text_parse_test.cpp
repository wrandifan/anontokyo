/*
** anontokyo, a fork of Taiga 1.4.1. GPLv3, see src/organize/text.h.
**
** Differential tests: tests/golden/text_cases.json holds what the Python
** prototype produced for every file and folder name of the real library
** (made by tools/golden/make_cases.py). The C++ port must agree.
*/

#include "../third_party/doctest.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>

#include <nlohmann/json.hpp>

#include "organize/parse.h"
#include "organize/relations.h"
#include "organize/text.h"

namespace fs = std::filesystem;
using namespace organize;
using nlohmann::json;

namespace {

std::wstring W(const json& j) { return FromUtf8(j.get<std::string>()); }

std::optional<json> LoadCases() {
  const auto path = fs::path(__FILE__).parent_path().parent_path() / "golden" / "text_cases.json";
  std::ifstream in(path, std::ios::binary);
  if (!in) return std::nullopt;
  std::stringstream ss;
  ss << in.rdbuf();
  return json::parse(ss.str());
}

// Reports at most this many mismatches, then the count.
struct Mismatches {
  const char* what;
  int count = 0;
  std::string first;
  void Add(const std::string& text) {
    if (count++ < 12) first += "\n  " + text;
  }
  ~Mismatches() {
    if (count) {
      INFO(what << ": " << count << " mismatches" << first);
      CHECK(count == 0);
    }
  }
};

}  // namespace

TEST_CASE("text: hand-picked cases") {
  CHECK(SanitizeName(L"Re:Zero  <kara>  \"Hajimeru\"?") == L"Re Zero kara Hajimeru");
  CHECK(FolderName(L"Ojisan wa Kawaii Mono ga Osuki.") == L"Ojisan wa Kawaii Mono ga Osuki");
  CHECK(FolderName(L"Ojisan wa Kawaii Mono ga Osuki.", false) == L"Ojisan wa Kawaii Mono ga Osuki.");
  const std::wstring long_title =
      L"Tensei shitara Slime Datta Ken: Kono Subarashii Sekai ni Shukufuku wo! Meguru Meguru Isekai Monogatari Zoku";
  const auto capped = FolderName(long_title);
  CHECK(capped.size() <= kMaxNameLength);
  CHECK(capped.back() != L' ');
  CHECK(SplitExt(L"a.b.mkv").second == L".mkv");
  CHECK(SplitExt(L".hidden").second == L"");
  CHECK(NormalizeForMatch(L"  Re:Zero!! 2nd-Season ") == L"re zero 2nd season");
  CHECK(SequenceRatio(L"", L"") == 1.0);
  CHECK(SequenceRatio(L"abc", L"") == 0.0);
  CHECK(IsExtra(L"[Judas] Show - NCOP1.mkv"));
  CHECK(IsExtra(L"[Grp] Show - PV 2 [BD].mkv"));
  CHECK_FALSE(IsExtra(L"[Grp] Opening Moves - 01.mkv"));
  CHECK(ExtraTitle(L"[Judas] Yozakura Quartet Hana No Uta - NCOP 1.mkv") == L"Yozakura Quartet Hana No Uta");
  CHECK(VideoStem(L"[G] Show - 01.ja.srt") == L"[G] Show - 01");
  CHECK(VideoStem(L"[G] Show - 01.mkv") == L"[G] Show - 01");
}

TEST_CASE("parse: hand-picked cases") {
  auto p = ParseFilename(L"[ASW] Sousou no Frieren - 12v2 [1080p HEVC x265 10Bit][AAC].mkv");
  CHECK(p.title == L"Sousou no Frieren");
  CHECK(p.episode == 12);
  CHECK(p.season == 1);

  p = ParseFilename(L"[Grp] Show - 01-12 [BD].mkv");  // batch
  CHECK_FALSE(p.episode.has_value());

  // Folder fallback and the S01E01 lead: the show name comes from the folder.
  p = ParseFilename(L"S01E05-Episode Title [ABCD1234].mkv", L"Z:\\anime\\2020\\Fall\\Some Show");
  CHECK(p.title == L"Some Show");
  CHECK(p.episode == 5);

  CHECK(BuildNewName(L"[Grp] Show - 01.mkv") == L"[Grp] Show - 01.mkv");  // idempotent
  CHECK(BuildNewName(L"[ASW] Show - 05v2 [1080p HEVC x265 10Bit][AAC].mkv") ==
        L"[ASW] Show - 05v2 [1080p HEVC x265 10Bit][AAC].mkv");
}

TEST_CASE("differential: file-name functions match the prototype") {
  const auto cases = LoadCases();
  if (!cases) { MESSAGE("tests/golden/text_cases.json missing; run tools/golden/make_cases.py"); return; }

  Mismatches extra{"is_extra"}, extra_title{"extra_title"}, stem{"video_stem"}, parse{"parse_filename"},
      build{"build_new_name"}, build_override{"build_new_name(override)"};

  for (const auto& c : (*cases)["files"]) {
    const auto name = W(c["name"]);
    const auto parent = W(c["parent"]);
    const auto label = c["name"].get<std::string>() + "  [folder " + c["parent"].get<std::string>() + "]";

    if (IsExtra(name) != c["extra"].get<bool>()) extra.Add(label);
    if (ToUtf8(ExtraTitle(name)) != c["extra_title"].get<std::string>())
      extra_title.Add(label + "\n    got:  " + ToUtf8(ExtraTitle(name)) + "\n    want: " + c["extra_title"].get<std::string>());
    if (ToUtf8(VideoStem(name)) != c["stem"].get<std::string>()) stem.Add(label);

    if (!c.contains("parse")) continue;
    const auto got = ParseFilename(name, parent);
    const auto& want = c["parse"];
    const bool want_has_ep = !want[2].is_null();
    const bool same = ToUtf8(got.title) == want[0].get<std::string>() && got.season == want[1].get<int>() &&
                      got.episode.has_value() == want_has_ep &&
                      (!want_has_ep || *got.episode == want[2].get<int>()) &&
                      ToUtf8(got.ext) == want[3].get<std::string>();
    if (!same) {
      parse.Add(label + "\n    got:  [" + ToUtf8(got.title) + "] s" + std::to_string(got.season) + " ep " +
                (got.episode ? std::to_string(*got.episode) : "-") + "\n    want: " + want.dump());
    }

    const auto built = BuildNewName(name, {}, {}, parent);
    if (ToUtf8(built) != c["build"].get<std::string>())
      build.Add(label + "\n    got:  " + ToUtf8(built) + "\n    want: " + c["build"].get<std::string>());

    const auto over = BuildNewName(name, std::wstring(L"Re:Zero kara Hajimeru Isekai Seikatsu 3rd Season"), 7, parent);
    if (ToUtf8(over) != c["build_override"].get<std::string>())
      build_override.Add(label + "\n    got:  " + ToUtf8(over) + "\n    want: " + c["build_override"].get<std::string>());
  }
}

TEST_CASE("differential: folder names and similarity match the prototype") {
  const auto cases = LoadCases();
  if (!cases) { MESSAGE("tests/golden/text_cases.json missing"); return; }

  Mismatches folder{"folder_name"}, keep_dot{"folder_name(keep dot)"}, sanitize{"sanitize_name"},
      normalize{"normalize"}, ratio{"SequenceMatcher ratio"};

  for (const auto& c : (*cases)["folders"]) {
    const auto name = W(c["name"]);
    const auto label = c["name"].get<std::string>();
    if (ToUtf8(FolderName(name)) != c["folder"].get<std::string>()) folder.Add(label);
    if (ToUtf8(FolderName(name, false)) != c["folder_keep_dot"].get<std::string>()) keep_dot.Add(label);
    if (ToUtf8(SanitizeName(name)) != c["sanitize"].get<std::string>()) sanitize.Add(label);
    if (ToUtf8(NormalizeForMatch(name)) != c["normalize"].get<std::string>()) normalize.Add(label);
  }

  for (const auto& c : (*cases)["ratios"]) {
    const auto a = NormalizeForMatch(W(c["guess"]));
    const auto b = NormalizeForMatch(W(c["candidate"]));
    const double got = SequenceRatio(a, b);
    if (std::fabs(got - c["ratio"].get<double>()) > 1e-12)
      ratio.Add(c["guess"].get<std::string>() + " | " + c["candidate"].get<std::string>() + " got " +
                std::to_string(got) + " want " + std::to_string(c["ratio"].get<double>()));
  }
}

TEST_CASE("differential: anime-relations redirects match the prototype") {
  const auto cases = LoadCases();
  if (!cases) { MESSAGE("tests/golden/text_cases.json missing"); return; }
  const auto rules = Relations::Load((fs::path(__FILE__).parent_path().parent_path() / "golden" / "anime-relations.txt").wstring());
  CHECK(rules.size() == (*cases)["relation_rule_count"].get<size_t>());

  Mismatches redirect{"redirect_episode"};
  for (const auto& c : (*cases)["relations"]) {
    const auto got = rules.Redirect(c[0].get<int>(), c[1].get<int>());
    if (got.first != c[2].get<int>() || got.second != c[3].get<int>())
      redirect.Add("id " + c[0].dump() + " ep " + c[1].dump() + " got " + std::to_string(got.first) + ":" +
                   std::to_string(got.second) + " want " + c[2].dump() + ":" + c[3].dump());
  }
}
