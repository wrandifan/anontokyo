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

#include <atomic>
#include <string>
#include <utility>

namespace organize {

// Only one operation that moves library files may run at a time: Apply, Undo, Keep-one, embedding
// subtitles and the automation all take this token first, so they can never overlap. It is a flag,
// not a mutex, so it may be taken on one thread and released on another. Previews and read-only
// scans do not need it.
class OperationToken {
public:
  // An empty token (operator bool false) when another operation holds it; Holder() names that one.
  static OperationToken TryAcquire(const wchar_t* who) {
    OperationToken token;
    const wchar_t* expected = nullptr;
    if (Slot().compare_exchange_strong(expected, who)) token.held_ = true;
    return token;
  }
  static std::wstring Holder() {
    const wchar_t* who = Slot().load();
    return who ? who : L"";
  }

  OperationToken() = default;
  OperationToken(OperationToken&& other) noexcept : held_(std::exchange(other.held_, false)) {}
  OperationToken& operator=(OperationToken&& other) noexcept {
    if (this != &other) { Release(); held_ = std::exchange(other.held_, false); }
    return *this;
  }
  OperationToken(const OperationToken&) = delete;
  OperationToken& operator=(const OperationToken&) = delete;
  ~OperationToken() { Release(); }

  explicit operator bool() const { return held_; }

private:
  void Release() {
    if (held_) { Slot().store(nullptr); held_ = false; }
  }
  static std::atomic<const wchar_t*>& Slot() {
    static std::atomic<const wchar_t*> slot{nullptr};
    return slot;
  }
  bool held_ = false;
};

}  // namespace organize
