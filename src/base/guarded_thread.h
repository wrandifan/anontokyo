/*
** anontokyo, a fork of Taiga 1.4.1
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

#include <exception>
#include <string>
#include <thread>
#include <utility>

namespace base {

// A worker thread must not let an exception escape: that ends the whole program.
// `on_error` runs on the worker thread with the error text; it has to release
// whatever the work held (busy flags, tokens) and marshal to the UI thread itself.
template <class Work, class OnError>
std::thread GuardedThread(Work work, OnError on_error) {
  return std::thread([work = std::move(work), on_error = std::move(on_error)]() mutable {
    std::string what = "unexpected error";
    try {
      work();
      return;
    } catch (const std::exception& e) {
      what = e.what();
    } catch (...) {
    }
    try {
      on_error(what);
    } catch (...) {
    }
  });
}

}  // namespace base
