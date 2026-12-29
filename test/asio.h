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

#if __cpp_exceptions

#include <chrono>

#include <boost/asio.hpp>

#include "../corral/CpuThreadPool.h"
#include "../corral/Thread.h"
#include "../corral/asio.h"
#include "../corral/corral.h"
#include "helpers.h"


#ifdef ASIO_STANDALONE
#include <asio.hpp>

#include "../corral/asio-standalone.h"
#define CORRAL_ASIOS                                                           \
    corral::detail::BoostAsioImpl, corral::detail::StandaloneAsioImpl
#else
#define CORRAL_ASIOS corral::detail::BoostAsioImpl
#endif


/// Like CORRAL_TEST_CASE_IMPL(), but runs the test body through
/// corral::runThreaded(), so the test can spawn and talk
/// to other Threads.
#define CORRAL_IOTHREAD_TEST_CASE_IMPL(EventLoopType, eventLoopArg, ...)       \
    CORRAL_IOTHREAD_TEST_CASE_IMPL_1(__COUNTER__, EventLoopType, eventLoopArg, \
                                     __VA_ARGS__)
#define CORRAL_IOTHREAD_TEST_CASE_IMPL_1(counter, EventLoopType, eventLoopArg, \
                                         ...)                                  \
    CORRAL_IOTHREAD_TEST_CASE_IMPL_2(counter, EventLoopType, eventLoopArg,     \
                                     __VA_ARGS__)
#define CORRAL_IOTHREAD_TEST_CASE_IMPL_2(counter, EventLoopType, eventLoopArg, \
                                         ...)                                  \
    static ::corral::Task<void> test_body_##counter(EventLoopType&);           \
    CATCH_TEST_CASE(__VA_ARGS__) {                                             \
        EventLoopType eventLoop;                                               \
        ::corral::runThreaded(eventLoop,                                       \
                              [&] { return test_body_##counter(eventLoop); }); \
    }                                                                          \
    static ::corral::Task<void> test_body_##counter(EventLoopType& eventLoopArg)

#define CORRAL_BOOST_ASIO_TEST_CASE(...)                                       \
    CORRAL_IOTHREAD_TEST_CASE_IMPL(boost::asio::io_context, io, __VA_ARGS__)


#define CORRAL_MULTI_ASIO_TEST_CASE(name, tags)                                \
    CORRAL_MULTI_ASIO_TEST_CASE_IMPL_1(__COUNTER__, name, tags)
#define CORRAL_MULTI_ASIO_TEST_CASE_IMPL_1(counter, name, tags)                \
    CORRAL_MULTI_ASIO_TEST_CASE_IMPL_2(counter, name, tags)
#define CORRAL_MULTI_ASIO_TEST_CASE_IMPL_2(counter, name, tags)                \
    template <class Asio>                                                      \
    static ::corral::Task<void> test_body_##counter(                           \
            typename Asio::io_context&);                                       \
    CATCH_TEMPLATE_TEST_CASE(name, tags, CORRAL_ASIOS) {                       \
        typename TestType::io_context io;                                      \
        ::corral::runThreaded(                                                 \
                io, [&] { return test_body_##counter<TestType>(io); });        \
    }                                                                          \
    template <class Asio>                                                      \
    static ::corral::Task<void> test_body_##counter(                           \
            typename Asio::io_context& io)


#endif
