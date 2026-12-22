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

#include <functional>
#include <vector>

#include "organize/local_files.h"

namespace ui {

// Adds the Japanese subtitle files that sit next to .mkv videos ("<video>.ja.ass",
// ".ja.srt") into the videos as a subtitle track tagged "ja", using the bundled
// mkvmerge (mkvtoolnix\mkvmerge.exe next to the program, MKVToolNix, GPL).
//
// Safe by construction: asks first, writes a new file next to the video, checks
// it (same duration, one more subtitle track, Japanese track present) and only
// then swaps it in. The original video and the external subtitle are moved to
// "Originals" inside the video's folder, never deleted; every swap is recorded in
// data\undo\embed-<time>.json. Runs in the background; `on_finished` is called on
// the UI thread.
void EmbedSubtitles(const std::vector<organize::LocalFile>& files, std::function<void()> on_finished = nullptr);

}  // namespace ui
