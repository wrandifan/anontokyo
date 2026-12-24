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

#include "organize/local_files.h"

#include <algorithm>
#include <cwctype>
#include <string>

#include <windows.h>

#include "organize/parse.h"
#include "organize/text.h"

namespace organize {

namespace {

constexpr size_t kProbeLimit = 300;  // files whose container is read

std::wstring Join(const std::vector<std::wstring>& parts) {
  std::wstring result;
  for (const auto& part : parts) {
    if (!result.empty())
      result += L' ';
    result += part;
  }
  return result;
}

bool StartsWithNoCase(const std::wstring& text, const std::wstring& prefix) {
  return text.size() >= prefix.size() &&
         ::CompareStringOrdinal(text.c_str(), static_cast<int>(prefix.size()), prefix.c_str(),
                                static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL;
}

int EpisodeNumber(const std::wstring& episode) {
  return episode.empty() ? 1 << 30 : _wtoi(episode.c_str());
}


// ---------------------------------------------------------------------------
// Matroska track probe: reads only the start of the file (the Tracks element).

struct Reader {
  const unsigned char* data;
  size_t size;
  size_t pos = 0;

  bool ReadId(uint32_t& id) {
    if (pos >= size) return false;
    const unsigned char first = data[pos];
    int length = 1;
    while (length <= 4 && !(first & (0x80 >> (length - 1)))) ++length;
    if (length > 4 || pos + length > size) return false;
    id = 0;
    for (int i = 0; i < length; ++i) id = (id << 8) | data[pos + i];
    pos += length;
    return true;
  }

  // Returns false on error; `unknown` is set for the reserved all-ones size.
  bool ReadSize(uint64_t& value, bool& unknown) {
    if (pos >= size) return false;
    const unsigned char first = data[pos];
    int length = 1;
    while (length <= 8 && !(first & (0x80 >> (length - 1)))) ++length;
    if (length > 8 || pos + length > size) return false;
    value = first & (0xFF >> length);
    bool all_ones = value == static_cast<uint64_t>(0xFF >> length);
    for (int i = 1; i < length; ++i) {
      value = (value << 8) | data[pos + i];
      if (data[pos + i] != 0xFF) all_ones = false;
    }
    unknown = all_ones;
    pos += length;
    return true;
  }
};

uint64_t ReadUInt(const unsigned char* d, size_t n) {
  uint64_t v = 0;
  for (size_t i = 0; i < n && i < 8; ++i) v = (v << 8) | d[i];
  return v;
}

std::wstring AsciiToWide(const unsigned char* d, size_t n) {
  std::wstring s;
  for (size_t i = 0; i < n && d[i]; ++i) s += static_cast<wchar_t>(d[i]);
  return s;
}

struct Track {
  int type = 0;  // 1 video, 2 audio, 17 subtitle
  std::string codec;
  std::wstring language;
  std::wstring name;
  uint64_t width = 0, height = 0, channels = 0;
  bool ten_bit = false;
};

void ParseTrackEntry(const unsigned char* d, size_t n, Track& track) {
  Reader r{d, n};
  while (r.pos < n) {
    uint32_t id;
    uint64_t size;
    bool unknown;
    if (!r.ReadId(id) || !r.ReadSize(size, unknown) || unknown || r.pos + size > n) return;
    const unsigned char* body = d + r.pos;
    switch (id) {
      case 0x83: track.type = static_cast<int>(ReadUInt(body, size)); break;
      case 0x86: track.codec.assign(reinterpret_cast<const char*>(body), size); break;
      case 0x22B59C: track.language = AsciiToWide(body, size); break;
      case 0x536E: track.name = AsciiToWide(body, size); break;
      case 0x63A2:  // CodecPrivate: HEVC (hvcC) profile 2 = Main 10, AVC (avcC) profile 110 = High 10
        if (track.codec.find("HEVC") != std::string::npos && size >= 2)
          track.ten_bit = (body[1] & 0x1F) == 2;
        else if (track.codec.find("AVC") != std::string::npos && size >= 2)
          track.ten_bit = body[1] == 110 || body[1] == 122 || body[1] == 244;
        break;
      case 0xE0: {  // Video
        Reader v{body, static_cast<size_t>(size)};
        while (v.pos < v.size) {
          uint32_t vid; uint64_t vs; bool vu;
          if (!v.ReadId(vid) || !v.ReadSize(vs, vu) || vu || v.pos + vs > v.size) break;
          if (vid == 0xB0) track.width = ReadUInt(v.data + v.pos, vs);
          if (vid == 0xBA) track.height = ReadUInt(v.data + v.pos, vs);
          v.pos += vs;
        }
        break;
      }
      case 0xE1: {  // Audio
        Reader a{body, static_cast<size_t>(size)};
        while (a.pos < a.size) {
          uint32_t aid; uint64_t as; bool au;
          if (!a.ReadId(aid) || !a.ReadSize(as, au) || au || a.pos + as > a.size) break;
          if (aid == 0x9F) track.channels = ReadUInt(a.data + a.pos, as);
          a.pos += as;
        }
        break;
      }
    }
    r.pos += size;
  }
}

std::wstring VideoCodecName(const std::string& id) {
  if (id.find("HEVC") != std::string::npos) return L"HEVC";
  if (id.find("AVC") != std::string::npos) return L"H.264";
  if (id.find("AV1") != std::string::npos) return L"AV1";
  if (id.find("VP9") != std::string::npos) return L"VP9";
  if (id.find("MPEG2") != std::string::npos) return L"MPEG-2";
  return AsciiToWide(reinterpret_cast<const unsigned char*>(id.c_str()), id.size());
}

std::wstring AudioCodecName(const std::string& id) {
  if (id.find("EAC3") != std::string::npos) return L"E-AC3";
  if (id.find("AAC") != std::string::npos) return L"AAC";
  if (id.find("AC3") != std::string::npos) return L"AC3";
  if (id.find("OPUS") != std::string::npos) return L"Opus";
  if (id.find("FLAC") != std::string::npos) return L"FLAC";
  if (id.find("TRUEHD") != std::string::npos) return L"TrueHD";
  if (id.find("DTS") != std::string::npos) return L"DTS";
  if (id.find("VORBIS") != std::string::npos) return L"Vorbis";
  return AsciiToWide(reinterpret_cast<const unsigned char*>(id.c_str()), id.size());
}

std::wstring SubtitleCodecName(const std::string& id) {
  if (id.find("ASS") != std::string::npos || id.find("SSA") != std::string::npos) return L"ass";
  if (id.find("UTF8") != std::string::npos) return L"srt";
  if (id.find("WEBVTT") != std::string::npos) return L"vtt";
  if (id.find("PGS") != std::string::npos) return L"PGS";
  if (id.find("VOBSUB") != std::string::npos) return L"VobSub";
  return L"sub";
}

// Fills the video/audio/subtitle details from a .mkv/.webm header. Returns false
// if the file is not Matroska or the tracks could not be read.
bool ProbeMatroska(const std::wstring& path, LocalFile& file) {
  std::vector<unsigned char> buffer(256 * 1024);
  DWORD read = 0;
  // Network shares sometimes fail the first access; try a few times
  for (int attempt = 0; attempt < 3 && read < 64; ++attempt) {
    if (attempt > 0)
      ::Sleep(100);
    HANDLE handle = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
      continue;
    if (!::ReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
      read = 0;
    ::CloseHandle(handle);
  }
  if (read < 64)
    return false;

  Reader top{buffer.data(), read};
  uint32_t id;
  uint64_t size;
  bool unknown;
  // EBML header, then the Segment
  if (!top.ReadId(id) || id != 0x1A45DFA3 || !top.ReadSize(size, unknown) || unknown)
    return false;
  top.pos += size;
  if (!top.ReadId(id) || id != 0x18538067 || !top.ReadSize(size, unknown))
    return false;

  std::vector<Track> tracks;
  while (top.pos < top.size) {  // children of the Segment
    if (!top.ReadId(id) || !top.ReadSize(size, unknown) || unknown)
      break;
    if (id == 0x1654AE6B) {  // Tracks
      if (top.pos + size > top.size)
        break;
      Reader t{top.data + top.pos, static_cast<size_t>(size)};
      while (t.pos < t.size) {
        uint32_t tid; uint64_t ts; bool tu;
        if (!t.ReadId(tid) || !t.ReadSize(ts, tu) || tu || t.pos + ts > t.size) break;
        if (tid == 0xAE) {
          Track track;
          ParseTrackEntry(t.data + t.pos, static_cast<size_t>(ts), track);
          tracks.push_back(std::move(track));
        }
        t.pos += ts;
      }
      break;
    }
    if (id == 0x1F43B675)  // Cluster: no Tracks before the media data
      break;
    top.pos += size;
  }
  if (tracks.empty())
    return false;

  std::wstring audio, embedded;
  std::vector<std::wstring> japanese_subs, other_subs;
  for (const auto& track : tracks) {
    if (track.type == 1 && file.video.empty()) {
      file.video = VideoCodecName(track.codec);
      if (track.ten_bit) file.video += L" 10bit";
      if (track.height) {
        const uint64_t h = track.height, w = track.width;
        file.resolution = (h >= 2000 || w >= 3800) ? L"2160p"
                          : (h >= 1000 || w >= 1900) ? L"1080p"
                          : (h >= 700 || w >= 1250)  ? L"720p"
                                                     : std::to_wstring(h) + L"p";
      }
    } else if (track.type == 2) {
      std::wstring entry = AudioCodecName(track.codec);
      if (track.channels == 6) entry += L" 5.1"; else if (track.channels == 2) entry += L" 2.0";
      if (!track.language.empty() && track.language != L"und") entry += L" (" + track.language + L")";
      if (!audio.empty()) audio += L", ";
      audio += entry;
    } else if (track.type == 17) {
      std::wstring entry = track.language.empty() || track.language == L"und" ? L"?" : track.language;
      entry += L" " + SubtitleCodecName(track.codec);
      const bool japanese = track.language == L"jpn" || track.language == L"ja";
      (japanese ? japanese_subs : other_subs).push_back(entry);
    }
  }
  for (const auto* list : {&japanese_subs, &other_subs}) {
    for (const auto& entry : *list) {
      if (!embedded.empty()) embedded += L", ";
      embedded += entry;
    }
  }
  if (!audio.empty()) file.audio = audio;
  file.embedded_subtitles = embedded;
  return true;
}

void ScanDirectory(const std::wstring& dir, std::vector<LocalFile>& out, size_t limit,
                   size_t& probed) {
  WIN32_FIND_DATAW data;
  HANDLE handle = ::FindFirstFileW((dir + L"\\*").c_str(), &data);
  if (handle == INVALID_HANDLE_VALUE)
    return;

  std::vector<std::wstring> subdirectories;
  std::vector<std::pair<std::wstring, uint64_t>> videos;
  std::vector<std::wstring> subtitle_files;

  do {
    if (data.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
      continue;
    const std::wstring name = data.cFileName;
    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      if (name != L"." && name != L".." && name != L"Originals")
        subdirectories.push_back(name);
      continue;
    }
    const auto [stem, ext] = SplitExt(name);
    if (IsVideoExt(ext)) {
      const uint64_t size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
      videos.emplace_back(name, size);
    } else if (IsSubtitleExt(ext)) {
      subtitle_files.push_back(name);
    }
  } while (::FindNextFileW(handle, &data));
  ::FindClose(handle);

  for (const auto& [name, size] : videos) {
    if (out.size() >= limit)
      return;

    LocalFile file;
    file.path = dir + L"\\" + name;
    file.name = name;
    file.size = size;

    const auto fields = ParseRaw(name);
    file.group = fields.group;
    file.resolution = fields.resolution;
    file.video = Join(fields.video_terms);
    file.audio = Join(fields.audio_terms);
    if (!fields.episodes.empty()) {
      file.episode = fields.episodes.front();
      if (fields.episodes.size() > 1)
        file.episode += L"-" + fields.episodes.back();
    }

    if (probed < kProbeLimit && ToLowerAscii(SplitExt(name).second) == L".mkv") {
      ++probed;
      ProbeMatroska(file.path, file);  // container details override the name's tags
    }

    // Subtitles: same name, optional language tag ("Show - 01.ja.srt")
    const auto stem = SplitExt(name).first;
    for (const auto& sub : subtitle_files) {
      if (!StartsWithNoCase(sub, stem + L"."))
        continue;
      file.subtitles.push_back(sub.substr(stem.size() + 1));
    }

    out.push_back(std::move(file));
  }

  std::sort(subdirectories.begin(), subdirectories.end());
  for (const auto& sub : subdirectories) {
    if (out.size() >= limit)
      return;
    ScanDirectory(dir + L"\\" + sub, out, limit, probed);
  }
}

}  // namespace

LocalFile DescribeLocalFile(const std::wstring& path) {
  LocalFile file;
  file.path = path;
  const auto slash = path.find_last_of(L"\\/");
  const std::wstring dir = slash == std::wstring::npos ? L"." : path.substr(0, slash);
  file.name = slash == std::wstring::npos ? path : path.substr(slash + 1);

  WIN32_FILE_ATTRIBUTE_DATA attributes;
  if (::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes))
    file.size = (static_cast<uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;

  const auto fields = ParseRaw(file.name);
  file.group = fields.group;
  file.resolution = fields.resolution;
  file.video = Join(fields.video_terms);
  file.audio = Join(fields.audio_terms);
  if (ToLowerAscii(SplitExt(file.name).second) == L".mkv")
    ProbeMatroska(file.path, file);

  const auto stem = SplitExt(file.name).first;
  WIN32_FIND_DATAW data;
  HANDLE handle = ::FindFirstFileW((dir + L"\\" + stem + L".*").c_str(), &data);
  if (handle != INVALID_HANDLE_VALUE) {
    do {
      const std::wstring sub = data.cFileName;
      if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && IsSubtitleExt(SplitExt(sub).second) &&
          StartsWithNoCase(sub, stem + L"."))
        file.subtitles.push_back(sub.substr(stem.size() + 1));
    } while (::FindNextFileW(handle, &data));
    ::FindClose(handle);
  }
  return file;
}

bool HasJapaneseSubtitles(const LocalFile& file) {
  // Language tags: ja, jp, jap in any case ("jpn" is what Matroska stores, so it counts too).
  const auto has_tag = [](const std::wstring& text) {
    std::wstring token;
    const auto is_tag = [&]() {
      const auto t = ToLowerAscii(token);
      return t == L"ja" || t == L"jp" || t == L"jap" || t == L"jpn";
    };
    for (const wchar_t ch : text) {
      if (iswalnum(ch)) { token += ch; continue; }
      if (!token.empty() && is_tag()) return true;
      token.clear();
    }
    return !token.empty() && is_tag();
  };
  for (const auto& sub : file.subtitles)
    if (has_tag(sub)) return true;
  return has_tag(file.embedded_subtitles);
}

std::vector<LocalFile> ScanLocalFiles(const std::wstring& folder, size_t limit) {
  std::vector<LocalFile> files;
  std::wstring dir = folder;
  while (dir.size() > 3 && (dir.back() == L'\\' || dir.back() == L'/'))
    dir.pop_back();
  if (!dir.empty())
  {
    size_t probed = 0;
    ScanDirectory(dir, files, limit, probed);
  }

  std::stable_sort(files.begin(), files.end(), [](const LocalFile& a, const LocalFile& b) {
    const int ea = EpisodeNumber(a.episode), eb = EpisodeNumber(b.episode);
    if (ea != eb)
      return ea < eb;
    return a.name < b.name;
  });
  return files;
}

std::vector<int> MissingEpisodes(const std::vector<std::wstring>& episode_fields, int expected, bool* numbering_differs) {
  if (numbering_differs) *numbering_differs = false;
  std::vector<bool> have(static_cast<size_t>(std::max(expected, 0)) + 1, false);
  bool any = false;
  for (const auto& field : episode_fields) {
    // "07", "01-02", "12v2": every whole number found at the start of a part counts
    size_t i = 0;
    int first = -1, last = -1;
    const auto read = [&](int& out) {
      while (i < field.size() && !(field[i] >= L'0' && field[i] <= L'9')) ++i;
      if (i >= field.size()) return false;
      int n = 0;
      while (i < field.size() && field[i] >= L'0' && field[i] <= L'9' && n < 100000) n = n * 10 + (field[i++] - L'0');
      if (i < field.size() && field[i] == L'.') return false;  // 12.5: a special, not a regular episode
      out = n;
      return true;
    };
    if (!read(first)) continue;
    last = first;
    if (i < field.size() && field[i] == L'-') { ++i; if (!read(last) || last < first) last = first; }
    for (int ep = first; ep <= last && ep < first + 200; ++ep) {
      if (ep > expected) {
        if (numbering_differs) *numbering_differs = true;
        return {};
      }
      if (ep >= 1) { have[static_cast<size_t>(ep)] = true; any = true; }
    }
  }
  std::vector<int> missing;
  if (!any && expected > 0) {  // nothing numbered at all: nothing to compare
    return missing;
  }
  for (int ep = 1; ep <= expected; ++ep)
    if (!have[static_cast<size_t>(ep)]) missing.push_back(ep);
  return missing;
}

std::wstring FormatEpisodeRanges(const std::vector<int>& episodes) {
  std::wstring out;
  for (size_t i = 0; i < episodes.size();) {
    size_t j = i;
    while (j + 1 < episodes.size() && episodes[j + 1] == episodes[j] + 1) ++j;
    if (!out.empty()) out += L", ";
    out += std::to_wstring(episodes[i]);
    if (j > i) out += (j == i + 1 ? L", " : L"-") + std::to_wstring(episodes[j]);
    i = j + 1;
  }
  return out;
}

}  // namespace organize
