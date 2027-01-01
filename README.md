# Taiga

> **anontokyo** is a fork of Taiga 1.4.1 that adds library organizing, Japanese subtitles (via the bundled
> [Hato](https://github.com/SonicSandbox/hato)) and an airing schedule. See [ANONTOKYO.md](ANONTOKYO.md).
> Not affiliated with the Taiga project.


## Built around a NAS library

anontokyo is shaped by one setup: the anime library lives on a NAS (a network share), the downloader runs on
another machine, and the PC only plays and manages things. It works with a local folder too, but the defaults
follow that setup:

- **Share paths.** `Z:\anime` and `\\server\share\anime` are treated as the same folder, so a library linked
  through a mapped drive or a UNC path keeps its links either way.
- **Slow shares don't freeze the app.** Folders are listed and linked on a background thread at startup,
  and the organizer previews and scans run off the UI thread, with progress rows instead of a stuck window.
- **Nothing moves without a preview.** Organize, Fix and Dedupe show a dry run first, write an undo log for
  every move, never overwrite a file.
  The share has no recycle bin, so a mistaken move could not be taken back otherwise.
- **One layout.** Files end up in `Year\Season\<Romaji show folder>\`, named consistently, with folder names
  capped to stay under the Windows path limit on long network paths. Shows are matched to AniList, and anything
  doubtful goes to the Review page instead of being guessed.
- **Remote downloader.** Torrents can be sent to Deluge running on another machine (for example on the NAS),
  into the show's season folder, so a finished episode lands where the organizer would put it.
- **Subtitles and embedding on the share.** Japanese subtitles (Hato) are added as `.ja.*` files beside the
  video. Embedding them into an `.mkv` verifies the new file first and keeps the original in an `Originals`
  folder.
- **Your data stays local.** Settings, tokens, caches and the Deluge login live beside the exe or under
  `%AppData%\anontokyo`, never in the library and never in a release.

[![](https://img.shields.io/github/license/erengy/taiga)](https://github.com/erengy/taiga/blob/master/LICENSE)
[![](https://img.shields.io/github/v/release/erengy/taiga)](https://taiga.moe/download.php)
[![](https://img.shields.io/discord/423475967051169813?logo=discord)](https://discord.gg/yeGNktZ)
[![](https://img.shields.io/github/sponsors/erengy?logo=github)](https://github.com/sponsors/erengy)

[Taiga](https://taiga.moe) is an open-source desktop application for Windows. It automatically detects the anime videos you watch on your computer and synchronizes your progress with [AniList](https://anilist.co), [Kitsu](https://kitsu.io) or [MyAnimeList](https://myanimelist.net). It helps you manage your anime library, discover new series, share watched episodes and download new ones.

## Links

- [Changelog](https://github.com/erengy/taiga/wiki/Changelog)
- [Contribution guidelines](https://github.com/erengy/taiga/wiki/Guidelines)
- [How to compile](https://github.com/erengy/taiga/wiki/How-to-Compile)
- [Latest build](https://taiga.moe/latest.html)

### Related projects

- [Anime relations](https://github.com/erengy/anime-relations) (episode redirections)
- [Anisthesia](https://github.com/erengy/anisthesia) (media detection library)
- [Anitomy](https://github.com/erengy/anitomy) (anime video filename parser)
- [taiga.moe](https://github.com/erengy/taiga-moe) (home page of Taiga)

## License

Taiga is licensed under [GNU General Public License v3](https://www.gnu.org/licenses/gpl-3.0.html).
