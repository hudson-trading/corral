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

#include "ScopeGuard.h"
#include "platform.h"

#if CORRAL_HAS_MULTITHREADING && defined(CORRAL_POSIX)
#include <signal.h>
#endif

namespace corral::detail {

[[nodiscard]] inline auto blockSignals() {
#if CORRAL_HAS_MULTITHREADING && defined(CORRAL_POSIX)
    sigset_t set, savedSet;
    sigfillset(&set);
    sigdelset(&set, SIGSEGV); // these should not be blocked according
    sigdelset(&set, SIGBUS);  // to `man sigprocmask`
    sigdelset(&set, SIGFPE);
    sigdelset(&set, SIGILL);

    int r1 [[maybe_unused]] = pthread_sigmask(SIG_BLOCK, &set, &savedSet);
    CORRAL_ASSERT(r1 == 0 && "pthread_sigmask() failed");

    return ScopeGuard([savedSet]() {
        int r2 [[maybe_unused]] =
                pthread_sigmask(SIG_SETMASK, &savedSet, nullptr);
        CORRAL_ASSERT(r2 == 0 && "pthread_sigmask() failed");
    });
#else
    return std::monostate{};
#endif
}

} // namespace corral::detail
