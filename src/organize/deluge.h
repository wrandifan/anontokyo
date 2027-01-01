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

#pragma once

// Asks a Deluge WebUI (on this PC or elsewhere on the network) which torrents are not finished, so
// the planners leave their files alone. Read only: only logs in and lists torrents.

#include <filesystem>
#include <string>
#include <vector>

namespace organize {

struct DelugeConfig {
  std::string url;       // e.g. "http://192.168.1.10:8112"; empty turns the check off
  std::string password;  // the WebUI password
  bool hold_seeding = false;  // also leave the files of finished (seeding) torrents alone
  bool allow_untrusted_cert = false;  // HTTPS: accept a self-signed, expired or misnamed certificate
};

// The WebUI password at rest, protected with Windows DPAPI (current user): "dpapi:" + base64.
// ProtectSecret("") is ""; it returns the input unchanged if Windows cannot protect it.
// UnprotectSecret returns unprefixed input unchanged (older plain-text settings) and "" when a
// protected value cannot be decrypted (another user or PC).
std::string ProtectSecret(const std::string& plain);
std::string UnprotectSecret(const std::string& stored);

struct DelugeStatus {
  bool ok = false;
  std::wstring error;
  int unfinished = 0;    // torrents that are not complete
  int files = 0;         // files of those torrents
};

void SetDeluge(const DelugeConfig& config);
bool DelugeEnabled();

// Fetches the list now (also used by the Test button); the planners use a copy cached for 30 s.
DelugeStatus RefreshDeluge();

// Is this file part of an unfinished torrent? (false when the check is off or Deluge cannot be reached)
bool IsInUnfinishedTorrent(const std::filesystem::path& file);

// The last problem reaching Deluge ("" when fine or off).
std::wstring DelugeLastError();

// Sending torrents to Deluge instead of a watch folder. `path` is the first library folder as the
// Deluge machine sees it (for example "/mnt/pool/tank/anime"); empty turns sending off.
void SetDelugeLibraryPath(const std::string& path);
bool DelugeSendEnabled();  // connection set and library path known
// library path + "/" + relative (forward slashes, UTF-8)
std::string DelugeRemotePath(const std::string& relative);

struct DelugeAddResult {
  bool ok = false;
  std::wstring error;
  std::string id;
};
// Adds a .torrent (bytes) or a magnet link, saving to `download_location` (a path on the Deluge machine).
DelugeAddResult DelugeAddTorrent(const std::string& torrent_bytes, const std::string& magnet,
                                 const std::string& file_name, const std::string& download_location);
// After files were moved: removes from Deluge (keeping the files) every finished torrent that one of
// `original_paths` (where the files were before the move) belonged to. Returns how many were removed.
int DelugeRemoveFinishedFor(const std::vector<std::filesystem::path>& original_paths, std::wstring* error = nullptr);

// Finds the Deluge-side path of the library folder by looking for a torrent of Deluge's whose name
// exists directly inside `local_root` (for example saved to Z:\anime = /mnt/pool/tank/anime); "" if none.
std::string DelugeSuggestLibraryPath(const std::filesystem::path& local_root, std::wstring* error = nullptr);
// Deluge's own default download folder (a hint for the settings), "" when it cannot be read.
std::string DelugeDefaultDownloadFolder(std::wstring* error = nullptr);

// Matching only, for tests: torrent file paths relative to the save folder, e.g. "Show (Batch)/ep 01.mkv".
void SetUnfinishedFilesForTest(const std::vector<std::string>& relative_paths);
// Parsing only, for tests: the JSON-RPC "result" values of core.get_torrents_status.
int CountUnfinishedForTest(const std::string& status_json);

}  // namespace organize
