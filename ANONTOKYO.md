# anontokyo

A fork of [Taiga](https://github.com/erengy/taiga) 1.4.1 (native Win32, C++17, 64-bit) that is also a library manager.
AniList only; MyAnimeList and Kitsu support was removed.

## What it adds

- **Review** page: scans your library for files that need a decision (new files to organize, duplicates, orphan
  subtitles, videos without Japanese subtitles). Nothing is moved without a preview; every move writes an undo log.
- **Library organizer** (`src/organize`): `Year\Season\Show` folders, standard file names, AniList matching.
  Also builds as a command line tool (`tools\build-cli.bat`), with tests (`tools\build-tests.bat`).
- **Japanese subtitles**: "Fetch JA subs" uses the bundled [Hato](https://github.com/SonicSandbox/hato) to get
  subtitles from jimaku.cc, saved as `<video>.ja.ass|srt`. Needs your own free jimaku.cc API key (asked on first use).
  Per-show group preference, a global default and a blanket exclusion list.
- **Embed in mkv**: adds the external Japanese subtitle into the .mkv with the bundled `mkvmerge`
  ([MKVToolNix](https://mkvtoolnix.download), GPL). The original is kept in an `Originals` folder.
- **Schedule** page: a LiveChart-style week of airing episodes from AniList, with filters.
- Custom AniList list tabs (drag to reorder, counts, create from the tab bar), a task progress panel,
  a torrent-filter toggle on the Torrents toolbar.

## Building

Visual Studio 2022 Build Tools (toolset v143), submodules initialised, then apply the one local change to anitomy:

    git submodule update --init --recursive
    git -C deps/src/anitomy apply ../../../patches/anitomy-keywords.patch
    (build libcurl once, see deps\build.bat, then open project\vs2022\Taiga.sln, x64 Release)

## Privacy

Everything is stored beside the program in `data\` (portable mode). The release contains no account data; your
AniList token and jimaku key are stored only on your computer.

## License

GPL-3.0, like Taiga. Bundled: Hato (GPL-3.0-or-later, see `hato\THIRD_PARTY_LICENSES.md`), MKVToolNix (GPL-2.0),
and Taiga's own dependencies (anitomy, anisthesia, anime-relations, ...).
