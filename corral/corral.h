// This file is part of corral, a lightweight C++20 coroutine library.
//
// Copyright (c) 2024-2025 Hudson River Trading LLC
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

// Basic functionality
#include "Executor.h" // IWYU pragma: export
#include "Nursery.h"  // IWYU pragma: export
#include "Shared.h"   // IWYU pragma: export
#include "Task.h"     // IWYU pragma: export
#include "concepts.h" // IWYU pragma: export
#include "run.h"      // IWYU pragma: export
#include "utility.h"  // IWYU pragma: export
#include "wait.h"     // IWYU pragma: export

// Synchronization primitives
#include "CBPortal.h"   // IWYU pragma: export
#include "Channel.h"    // IWYU pragma: export
#include "Event.h"      // IWYU pragma: export
#include "ParkingLot.h" // IWYU pragma: export
#include "Semaphore.h"  // IWYU pragma: export
#include "Value.h"      // IWYU pragma: export

// Threading support
#include "CpuThreadPool.h"           // IWYU pragma: export
#include "DegenerateCpuThreadPool.h" // IWYU pragma: export
#include "Thread.h"                  // IWYU pragma: export
