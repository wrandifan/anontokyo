/*
** anontokyo, a fork of Taiga
** Copyright (C) 2010-2021, Eren Okka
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

#include <string>

#include "base/gfx.h"

namespace ui {

// The signed-in AniList user's profile picture (public CDN image, cached in data\avatar.jpg).
// SetAvatarUrl is called with the URL from the Viewer query; the file is downloaded again only
// when the URL changes. GetAvatar returns null until a picture is available.
void SetAvatarUrl(const std::string& url);
base::Image* GetAvatar();

}  // namespace ui
