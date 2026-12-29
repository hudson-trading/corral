// This file is part of corral, a lightweight C++20 coroutine library.
//
// Copyright (c) 2024-2026 Hudson River Trading LLC
// <opensource@hudson-trading.com>
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//
// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>

namespace corral {

namespace detail {
enum CancelState : uint8_t { None, Requested, Confirmed };
}

/// A representation of the cancellation status of a call
/// to `CpuThreadPool::run()` or `Thread::call()`,
/// that can be tested from within the task that's running in the thread pool.
class CancelToken {
  public:
    explicit CancelToken(std::atomic<detail::CancelState>& state) noexcept
      : state_(&state) {}

    /// Test whether cancellation has been requested. Once `true`
    /// is returned here, the cancellation is considered to have been taken:
    /// the corresponding call to `CpuThreadPool::run()` (or non-async flavor
    /// of `Thread::call()`) will terminate by propagating cancellation,
    /// and any value or error returned from the task will be ignored.
    /// So, don't check for cancellation until you're prepared to act on it.
    ///
    /// You may check for cancellation from any thread, as long as all accesses
    /// to the CancelToken are sequenced-before the task that received
    /// it completes.
    explicit operator bool() noexcept {
        detail::CancelState st = detail::CancelState::Requested;
        return state_->compare_exchange_strong(st,
                                               detail::CancelState::Confirmed,
                                               std::memory_order_acq_rel) ||
               st == detail::CancelState::Confirmed;
    }

    /// Allows to query for the cancellation status, but not mark
    /// the cancellation taken.
    bool peek() const noexcept {
        detail::CancelState st = state_->load(std::memory_order_acquire);
        return st == detail::CancelState::Requested ||
               st == detail::CancelState::Confirmed;
    }

    /// Marks the cancellation as taken.
    /// No-op if the cancellation was not requested or already consumed.
    void consume() noexcept {
        detail::CancelState st = detail::CancelState::Requested;
        state_->compare_exchange_strong(st, detail::CancelState::Confirmed,
                                        std::memory_order_release);
    }

  private /*fields*/:
    std::atomic<detail::CancelState>* state_;
};

} // namespace corral
