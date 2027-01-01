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

#include "organize/deluge.h"

#include <windows.h>
#include <wincrypt.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "organize/text.h"

#pragma comment(lib, "crypt32.lib")

namespace organize {

namespace {

using json = nlohmann::json;
namespace fs = std::filesystem;

std::mutex g_mutex;
DelugeConfig g_config;
std::unordered_map<std::wstring, std::vector<std::wstring>> g_by_name;  // lowercase file name -> relative paths
std::chrono::steady_clock::time_point g_fetched;
bool g_have_fetched = false;
std::wstring g_error;

std::wstring Lower(std::wstring s) {
  for (auto& c : s) c = static_cast<wchar_t>(::towlower(c));
  return s;
}

std::wstring Utf8ToW(const std::string& s) {
  if (s.empty()) return {};
  const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
  std::wstring w(n, L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
  return w;
}

// "Show (Batch)/ep 01.mkv" -> "show (batch)\\ep 01.mkv"
std::wstring Normalize(const std::string& relative) {
  auto w = Lower(Utf8ToW(relative));
  std::replace(w.begin(), w.end(), L'/', L'\\');
  return w;
}

std::wstring BaseName(const std::wstring& normalized) {
  const auto slash = normalized.find_last_of(L'\\');
  return slash == std::wstring::npos ? normalized : normalized.substr(slash + 1);
}

// Does `path` end with the whole path components `tail`? (both lowercase, backslashes)
bool EndsWithPath(const std::wstring& path, const std::wstring& tail) {
  if (path.size() < tail.size() || path.compare(path.size() - tail.size(), tail.size(), tail) != 0) return false;
  return path.size() == tail.size() || path[path.size() - tail.size() - 1] == L'\\';
}

void SetFiles(const std::vector<std::string>& relative_paths) {
  g_by_name.clear();
  for (const auto& r : relative_paths) {
    const auto n = Normalize(r);
    if (!n.empty()) g_by_name[BaseName(n)].push_back(n);
  }
}

// A string member, or `fallback` when it is missing or of another type
std::string StringOr(const json& object, const char* key, const char* fallback = "") {
  if (!object.is_object()) return fallback;
  const auto it = object.find(key);
  return it != object.end() && it->is_string() ? it->get<std::string>() : std::string(fallback);
}

// One JSON-RPC conversation (the WebUI keeps its login in a cookie, which WinHTTP handles).
class Rpc {
public:
  Rpc(const DelugeConfig& config, std::wstring* error) : error_(error) {
    std::wstring url(config.url.begin(), config.url.end());
    URL_COMPONENTS parts{sizeof(parts)};
    wchar_t host[256] = L"", path[512] = L"";
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 512;
    if (!::WinHttpCrackUrl(url.c_str(), 0, 0, &parts)) { *error_ = L"the address is not a valid URL"; return; }
    secure_ = parts.nScheme == INTERNET_SCHEME_HTTPS;
    std::wstring base = path;
    while (!base.empty() && base.back() == L'/') base.pop_back();
    path_ = base + L"/json";
    session_ = ::WinHttpOpen(L"anontokyo-library-manager/0.3", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                             WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session_) return;
    ::WinHttpSetTimeouts(session_, 4000, 4000, 10000, 15000);
    allow_untrusted_ = config.allow_untrusted_cert;
    connection_ = ::WinHttpConnect(session_, host, parts.nPort, 0);
  }
  ~Rpc() {
    if (connection_) ::WinHttpCloseHandle(connection_);
    if (session_) ::WinHttpCloseHandle(session_);
  }
  bool Ok() const { return connection_ != nullptr; }

  // Returns the "result" member, or nullopt (and sets the error).
  std::optional<json> Call(const char* method, const json& params) {
    if (!connection_) return std::nullopt;
    const std::string body = json{{"method", method}, {"params", params}, {"id", ++id_}}.dump(
        -1, ' ', false, json::error_handler_t::replace);
    HINTERNET request = ::WinHttpOpenRequest(connection_, L"POST", path_.c_str(), nullptr, WINHTTP_NO_REFERER,
                                             WINHTTP_DEFAULT_ACCEPT_TYPES, secure_ ? WINHTTP_FLAG_SECURE : 0);
    if (!request) { *error_ = L"cannot create the request"; return std::nullopt; }
    if (secure_ && allow_untrusted_) {  // only when the user asked: a home NAS may have a self-signed one
      DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                    SECURITY_FLAG_IGNORE_CERT_DATE_INVALID;
      ::WinHttpSetOption(request, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
    }
    std::optional<json> result;
    const wchar_t headers[] = L"Content-Type: application/json\r\nAccept: application/json";
    if (::WinHttpSendRequest(request, headers, static_cast<DWORD>(-1), const_cast<char*>(body.data()),
                             static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) &&
        ::WinHttpReceiveResponse(request, nullptr)) {
      DWORD status = 0, size = sizeof(status);
      ::WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
      std::string response;
      DWORD available = 0;
      while (::WinHttpQueryDataAvailable(request, &available) && available) {
        std::string chunk(available, '\0');
        DWORD read = 0;
        if (!::WinHttpReadData(request, chunk.data(), available, &read)) break;
        response.append(chunk.data(), read);
      }
      if (status != 200) {
        *error_ = L"HTTP " + std::to_wstring(status);
      } else {
        const auto parsed = json::parse(response, nullptr, false);
        if (!parsed.is_object()) *error_ = L"unexpected answer (is this the Deluge WebUI address?)";
        else if (parsed.contains("error") && parsed["error"].is_object())
          *error_ = Utf8ToW(StringOr(parsed["error"], "message", "Deluge returned an error"));
        else result = parsed.value("result", json());
      }
    } else {
      const DWORD code = ::GetLastError();
      if (code == ERROR_WINHTTP_SECURE_FAILURE)
        *error_ = L"the HTTPS certificate of the Deluge WebUI is not trusted (allow untrusted certificates "
                  L"in the Deluge settings, or use http)";
      else
        *error_ = L"cannot reach Deluge (network error " + std::to_wstring(code) + L")";
    }
    ::WinHttpCloseHandle(request);
    return result;
  }

private:
  std::wstring* error_;
  HINTERNET session_ = nullptr, connection_ = nullptr;
  std::wstring path_;
  bool secure_ = false;
  bool allow_untrusted_ = false;
  int id_ = 0;
};

// Torrents (id -> {progress, ...}) that are not complete.
std::vector<std::string> UnfinishedIds(const json& statuses, bool all = false) {
  std::vector<std::string> ids;
  if (!statuses.is_object()) return ids;
  for (auto it = statuses.begin(); it != statuses.end(); ++it) {
    const auto& t = it.value();
    if (!t.is_object()) continue;
    if (all) { ids.push_back(it.key()); continue; }
    // progress is 0-100; a torrent that is still checking or moving counts as busy too
    // a progress of an unexpected type counts as unfinished (the files are then left alone)
    const auto p = t.find("progress");
    const double progress = p == t.end() ? 100.0 : p->is_number() ? p->get<double>() : 0.0;
    const auto state = StringOr(t, "state");
    if (progress < 99.999 || state == "Checking" || state == "Allocating" || state == "Moving")
      ids.push_back(it.key());
  }
  return ids;
}

// Logs in and makes sure the WebUI is attached to a daemon. False (with `error`) when it is not.
bool Login(Rpc& rpc, const DelugeConfig& config, std::wstring* error) {
  if (!rpc.Ok()) {
    if (error->empty()) *error = L"cannot open a connection";
    return false;
  }
  const auto login = rpc.Call("auth.login", json::array({config.password}));
  if (!login) return false;
  if (!login->is_boolean() || !login->get<bool>()) { *error = L"wrong WebUI password"; return false; }

  auto connected = rpc.Call("web.connected", json::array());
  if (!connected) return false;
  if (!connected->is_boolean() || !connected->get<bool>()) {  // the WebUI is not attached to the daemon yet
    const auto hosts = rpc.Call("web.get_hosts", json::array());
    if (!hosts) return false;
    if (!hosts->is_array() || hosts->empty() || !(*hosts)[0].is_array()) {
      *error = L"the WebUI has no Deluge daemon to connect to";
      return false;
    }
    if (!rpc.Call("web.connect", json::array({(*hosts)[0][0]}))) return false;
  }
  return true;
}

std::string Base64(const std::string& in) {
  static const char* kChars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  size_t i = 0;
  for (; i + 2 < in.size(); i += 3) {
    const unsigned v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8) |
                       static_cast<unsigned char>(in[i + 2]);
    out += kChars[v >> 18]; out += kChars[(v >> 12) & 63]; out += kChars[(v >> 6) & 63]; out += kChars[v & 63];
  }
  if (i + 1 == in.size()) {
    const unsigned v = static_cast<unsigned char>(in[i]) << 16;
    out += kChars[v >> 18]; out += kChars[(v >> 12) & 63]; out += "==";
  } else if (i + 2 == in.size()) {
    const unsigned v = (static_cast<unsigned char>(in[i]) << 16) | (static_cast<unsigned char>(in[i + 1]) << 8);
    out += kChars[v >> 18]; out += kChars[(v >> 12) & 63]; out += kChars[(v >> 6) & 63]; out += '=';
  }
  return out;
}

std::string g_library_path;  // the first library folder as the Deluge machine sees it ("" = do not send)

DelugeStatus Fetch(const DelugeConfig& config, std::vector<std::string>* files) {
  DelugeStatus status;
  Rpc rpc(config, &status.error);
  if (!Login(rpc, config, &status.error)) return status;

  const auto all = rpc.Call("core.get_torrents_status", json::array({json::object(), json::array({"progress", "state"})}));
  if (!all) return status;
  const auto ids = UnfinishedIds(*all, config.hold_seeding);
  status.unfinished = static_cast<int>(ids.size());
  if (!ids.empty()) {
    const auto details = rpc.Call("core.get_torrents_status",
                                  json::array({json{{"id", ids}}, json::array({"files"})}));
    if (!details) return status;
    if (details->is_object()) {
      for (const auto& entry : *details) {
        const auto it = entry.find("files");
        if (it == entry.end() || !it->is_array()) continue;
        for (const auto& f : *it)
          if (f.is_object() && f.contains("path") && f["path"].is_string()) files->push_back(f["path"].get<std::string>());
      }
    }
  }
  status.files = static_cast<int>(files->size());
  status.ok = true;
  return status;
}

}  // namespace

std::string ProtectSecret(const std::string& plain) {
  if (plain.empty()) return {};
  DATA_BLOB in{static_cast<DWORD>(plain.size()), reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()))};
  DATA_BLOB out{};
  if (!::CryptProtectData(&in, L"anontokyo", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
    return plain;
  const std::string bytes(reinterpret_cast<const char*>(out.pbData), out.cbData);
  ::LocalFree(out.pbData);
  return "dpapi:" + Base64(bytes);
}

std::string UnprotectSecret(const std::string& stored) {
  if (stored.rfind("dpapi:", 0) != 0) return stored;
  const char* text = stored.c_str() + 6;
  DWORD size = 0;
  if (!::CryptStringToBinaryA(text, 0, CRYPT_STRING_BASE64, nullptr, &size, nullptr, nullptr) || !size) return {};
  std::string bytes(size, '\0');
  if (!::CryptStringToBinaryA(text, 0, CRYPT_STRING_BASE64, reinterpret_cast<BYTE*>(bytes.data()), &size, nullptr,
                              nullptr))
    return {};
  DATA_BLOB in{size, reinterpret_cast<BYTE*>(bytes.data())};
  DATA_BLOB out{};
  if (!::CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
  std::string plain(reinterpret_cast<const char*>(out.pbData), out.cbData);
  ::SecureZeroMemory(out.pbData, out.cbData);
  ::LocalFree(out.pbData);
  return plain;
}

void SetDelugeLibraryPath(const std::string& path) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_library_path = path;
  while (g_library_path.size() > 1 && (g_library_path.back() == '/' || g_library_path.back() == '\\')) g_library_path.pop_back();
}

bool DelugeSendEnabled() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return !g_config.url.empty() && !g_library_path.empty();
}

std::string DelugeRemotePath(const std::string& relative) {
  std::lock_guard<std::mutex> lock(g_mutex);
  std::string out = g_library_path;
  if (!relative.empty()) out += (out.empty() || out.back() != '/' ? "/" : "") + relative;
  return out;
}

DelugeAddResult DelugeAddTorrent(const std::string& torrent_bytes, const std::string& magnet,
                                 const std::string& file_name, const std::string& download_location) {
  DelugeAddResult result;
  DelugeConfig config;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    config = g_config;
  }
  if (config.url.empty()) { result.error = L"the Deluge connection is not set up"; return result; }
  Rpc rpc(config, &result.error);
  if (!Login(rpc, config, &result.error)) return result;
  // Save where we say and keep it there (no "move when completed"), so the torrent keeps seeding in place
  json options = {{"add_paused", false}, {"move_completed", false}};
  if (!download_location.empty()) options["download_location"] = download_location;
  const auto added = !magnet.empty() ? rpc.Call("core.add_torrent_magnet", json::array({magnet, options}))
                                     : rpc.Call("core.add_torrent_file", json::array({file_name, Base64(torrent_bytes), options}));
  if (!added) return result;
  if (added->is_string()) result.id = added->get<std::string>();
  result.ok = true;
  return result;
}

int DelugeRemoveFinishedFor(const std::vector<fs::path>& original_paths, std::wstring* error) {
  DelugeConfig config;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    config = g_config;
  }
  std::wstring ignored;
  if (!error) error = &ignored;
  if (config.url.empty() || original_paths.empty()) return 0;
  Rpc rpc(config, error);
  if (!Login(rpc, config, error)) return 0;
  const auto all = rpc.Call("core.get_torrents_status", json::array({json::object(), json::array({"progress", "state"})}));
  if (!all || !all->is_object()) return 0;
  std::vector<std::string> finished;
  const auto busy = UnfinishedIds(*all);  // not complete, checking or moving: never touched here
  for (auto it = all->begin(); it != all->end(); ++it)
    if (std::find(busy.begin(), busy.end(), it.key()) == busy.end()) finished.push_back(it.key());
  if (finished.empty()) return 0;
  const auto details = rpc.Call("core.get_torrents_status",
                                json::array({json{{"id", finished}}, json::array({"files", "save_path"})}));
  if (!details || !details->is_object()) return 0;

  std::vector<std::wstring> keys;
  for (const auto& p : original_paths) keys.push_back(Lower(p.wstring()));
  std::vector<std::string> remove;
  for (auto it = details->begin(); it != details->end(); ++it) {
    const auto files = it.value().find("files");
    if (files == it.value().end() || !files->is_array()) continue;
    // A file name alone can belong to an unrelated torrent, so the folder the torrent is saved in has
    // to match as well. The two machines mount the library differently, so only that folder's own name
    // is compared; a path with its own torrent folder ("Batch/ep 01.mkv") is distinctive by itself.
    auto save = Normalize(StringOr(it.value(), "save_path"));
    while (!save.empty() && save.back() == L'\\') save.pop_back();
    const auto save_name = BaseName(save);
    bool match = false;
    for (const auto& f : *files) {
      const auto rel = Normalize(StringOr(f, "path"));
      if (rel.empty()) continue;
      const bool own_folder = rel.find(L'\\') != std::wstring::npos;
      for (const auto& key : keys)
        if ((!save_name.empty() && EndsWithPath(key, save_name + L"\\" + rel)) ||
            (own_folder && EndsWithPath(key, rel))) { match = true; break; }
      if (match) break;
    }
    if (match) remove.push_back(it.key());
  }
  int removed = 0;
  for (const auto& id : remove)
    if (rpc.Call("core.remove_torrent", json::array({id, false}))) ++removed;  // false: keep the files
  return removed;
}

std::string DelugeSuggestLibraryPath(const fs::path& local_root, std::wstring* error) {
  DelugeConfig config;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    config = g_config;
  }
  std::wstring ignored;
  if (!error) error = &ignored;
  if (config.url.empty()) return {};
  Rpc rpc(config, error);
  if (!Login(rpc, config, error)) return {};
  const auto all = rpc.Call("core.get_torrents_status", json::array({json::object(), json::array({"name", "save_path"})}));
  if (!all || !all->is_object()) return {};
  // A torrent saved straight into the library root has its name right there in the local root folder
  for (const auto& entry : *all) {
    const auto name = StringOr(entry, "name");
    const auto save = StringOr(entry, "save_path");
    if (name.empty() || save.empty()) continue;
    std::error_code ec;
    if (fs::exists(local_root / Utf8ToW(name), ec)) {
      std::string out = save;
      while (out.size() > 1 && (out.back() == '/' || out.back() == '\\')) out.pop_back();
      return out;
    }
  }
  return {};
}

std::string DelugeDefaultDownloadFolder(std::wstring* error) {
  DelugeConfig config;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    config = g_config;
  }
  std::wstring ignored;
  if (!error) error = &ignored;
  if (config.url.empty()) return {};
  Rpc rpc(config, error);
  if (!Login(rpc, config, error)) return {};
  const auto value = rpc.Call("core.get_config_value", json::array({"download_location"}));
  return value && value->is_string() ? value->get<std::string>() : std::string();
}

void SetDeluge(const DelugeConfig& config) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_config = config;
  g_by_name.clear();
  g_have_fetched = false;
  g_error.clear();
}

bool DelugeEnabled() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return !g_config.url.empty();
}

DelugeStatus RefreshDeluge() {
  DelugeConfig config;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    config = g_config;
  }
  if (config.url.empty()) return {};
  std::vector<std::string> files;
  auto status = Fetch(config, &files);
  std::lock_guard<std::mutex> lock(g_mutex);
  g_fetched = std::chrono::steady_clock::now();
  g_have_fetched = true;
  g_error = status.ok ? std::wstring() : status.error;
  if (status.ok) SetFiles(files);
  // on failure keep the previous list: better stale than empty
  return status;
}

bool IsInUnfinishedTorrent(const fs::path& file) {
  bool refresh = false;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_config.url.empty()) return false;
    const auto age = std::chrono::steady_clock::now() - g_fetched;
    refresh = !g_have_fetched || age > (g_error.empty() ? std::chrono::seconds(30) : std::chrono::seconds(120));
  }
  if (refresh) RefreshDeluge();

  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_by_name.empty()) return false;
  const auto key = Lower(file.wstring());
  const auto it = g_by_name.find(BaseName(key));
  if (it == g_by_name.end()) return false;
  for (const auto& rel : it->second) {
    if (key.size() < rel.size()) continue;
    if (key.compare(key.size() - rel.size(), rel.size(), rel) != 0) continue;
    if (key.size() == rel.size() || key[key.size() - rel.size() - 1] == L'\\') return true;
  }
  return false;
}

std::wstring DelugeLastError() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_config.url.empty() ? std::wstring() : g_error;
}

void SetUnfinishedFilesForTest(const std::vector<std::string>& relative_paths) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_config.url = "http://test.invalid";
  SetFiles(relative_paths);
  g_fetched = std::chrono::steady_clock::now();
  g_have_fetched = true;
  g_error.clear();
}

int CountUnfinishedForTest(const std::string& status_json) {
  return static_cast<int>(UnfinishedIds(json::parse(status_json)).size());
}

}  // namespace organize
