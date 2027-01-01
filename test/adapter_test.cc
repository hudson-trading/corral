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

#ifdef _WIN32
#define _USE_MATH_DEFINES 1
#endif

#include <cmath>
#include <functional>
#include <string>

#include "../corral/corral.h"
#include "TestEventLoop.h"
#include "helpers.h"

using namespace corral;
using namespace corral::testing;
using namespace std::chrono_literals;
using corral::detail::ScopeGuard;
using std::chrono::milliseconds;

#define CORRAL_TEST_CASE(...)                                                  \
    CORRAL_TEST_CASE_IMPL(TestEventLoop, t, __VA_ARGS__)

namespace {

//
// No-op awaitables
//

CORRAL_TEST_CASE("noop") {
    auto mkNoop = []() -> Task<> { return noop(); };
    co_await noop();
    co_await mkNoop();
    co_await mkNoop;
    co_await anyOf(mkNoop(), mkNoop());
    CORRAL_WITH_NURSERY(n) {
        n.start(mkNoop);
        co_return join;
    };
}

CORRAL_TEST_CASE("just-imm") {
    auto x = co_await just(42);
    CATCH_CHECK(x == 42);

    auto [y, z] = co_await allOf(just(1), just(2));
    CATCH_CHECK(y == 1);
    CATCH_CHECK(z == 2);

    int i;
    int& ri = co_await just<int&>(i);
    CATCH_CHECK(&ri == &i);

    auto p = std::make_unique<int>(42);
    auto q = co_await just(std::move(p));
    CATCH_CHECK(p == nullptr);
    CATCH_CHECK(*q == 42);

    auto& rq = co_await just<std::unique_ptr<int>&>(q);
    CATCH_CHECK(*q == 42);
    CATCH_CHECK(*rq == 42);
}


template <class T>
constexpr const bool FitsInline = corral::detail::ValueOrPromise<T>::FitsInline;

template <class T> Task<T> mkAsync(T v) {
    return just<T>(std::forward<T>(v));
}

CORRAL_TEST_CASE("just-async") {
    // Same as `just-imm`, but all just() are casted to Task<T>.
    static_assert(FitsInline<int>);
    static_assert(FitsInline<int*>);
    static_assert(FitsInline<uintptr_t>);
    static_assert(FitsInline<std::monostate>);
    static_assert(FitsInline<void>);

    static_assert(!FitsInline<std::vector<int>>);
    static_assert(!FitsInline<std::unique_ptr<int>>);
    static_assert(FitsInline<const std::vector<int>&>);

    auto x = co_await mkAsync(42);
    CATCH_CHECK(x == 42);

    auto [y, z] = co_await allOf(mkAsync(1), mkAsync(2));
    CATCH_CHECK(y == 1);
    CATCH_CHECK(z == 2);

    int i;
    int& ri = co_await mkAsync<int&>(i);
    CATCH_CHECK(&ri == &i);
    int&& rri = co_await mkAsync<int&&>(std::move(i));
    CATCH_CHECK(&rri == &i);

    auto p = std::make_unique<int>(42);
    auto q = co_await mkAsync(std::move(p));
    CATCH_CHECK(p == nullptr);
    CATCH_CHECK(*q == 42);

    auto& rq = co_await mkAsync<std::unique_ptr<int>&>(q);
    CATCH_CHECK(*q == 42);
    CATCH_CHECK(*rq == 42);

    float f = co_await Task<float>(justApx<float>(M_PI));
    CATCH_CHECK(fabs(f - float(M_PI)) < 8e-7);

    double df = co_await Task<double>(justApx<double>(M_PI));
    CATCH_CHECK(fabs(df - M_PI) < 1e-15);
}

//
// noncancellable() & disposable()
//

CORRAL_TEST_CASE("noncancellable-task-return") {
    auto t1 = [&]() -> Task<> { co_await t.sleep(1ms); };
    auto t2 = [&] { return corral::noncancellable(t1()); };
    co_await t2();
}

CORRAL_TEST_CASE("disposable") {
    auto [_, done] = co_await anyOf(t.sleep(3ms), [&]() -> Task<> {
        co_await disposable(t.sleep(5ms, uninterruptible));
        CATCH_CHECK(!"should not reach here");
    });
    CATCH_CHECK(t.now() == 5ms);
    CATCH_CHECK(!done);
}

CORRAL_TEST_CASE("complex-noncancellable-disposable-structure") {
    StageChecker stage;

    Event evt;
    auto [_, done] = co_await anyOf(t.sleep(3ms), [&]() -> Task<> {
        auto g2 = stage.requireOnExit(2);
        co_await disposable(
                anyOf(corral::noncancellable(
                              anyOf(evt,
                                    [&]() -> Task<> {
                                        auto g1 = stage.requireOnExit(1);
                                        co_await t.sleep(5ms);
                                        CATCH_CHECK(!"should not reach here");
                                    })),

                      untilCancelledAnd([&]() -> Task<> {
                          stage.require(0);
                          evt.trigger();
                          co_return;
                      })));
        CATCH_CHECK(!"should not reach here");
    });

    stage.require(3);
    CATCH_CHECK(!done);
    CATCH_CHECK(t.now() == 3ms);
}


//
// Shared
//

CORRAL_TEST_CASE("shared") {
    auto shared = Shared([&]() -> Task<int> {
        co_await t.sleep(5ms);
        co_return 42;
    });
    decltype(shared) empty;

    CATCH_CHECK(shared);
    CATCH_CHECK(shared.get() != nullptr);
    CATCH_CHECK(!empty);
    CATCH_CHECK(empty.get() == nullptr);

    auto use = [&](milliseconds delay = 0ms) -> Task<int> {
        if (delay != 0ms) {
            co_await t.sleep(delay);
        }
        int ret = co_await shared;
        CATCH_CHECK(t.now() == 5ms);
        CATCH_CHECK(ret == 42);
        co_return std::move(ret);
    };

    CATCH_SECTION("smoke") {
        auto [x, y] = co_await allOf(use(), use(1ms));
        CATCH_CHECK(x == 42);
        CATCH_CHECK(y == 42);
        CATCH_CHECK(t.now() == 5ms);
    }

    CATCH_SECTION("cancellation") {
        co_await anyOf(allOf(use(), use(1ms)), t.sleep(3ms));
        CATCH_CHECK(t.now() == 3ms);
    }
}

CORRAL_TEST_CASE("shared-no-cancel") {
    auto shared = Shared([&]() -> Task<> {
        ScopeGuard check([&] { CATCH_CHECK(t.now() == 5ms); });
        co_await t.sleep(10ms);
    });

    auto first = [&]() -> Task<> {
        co_await anyOf(shared, t.sleep(2ms));
        CATCH_CHECK(t.now() == 2ms);
    };

    auto second = [&]() -> Task<> {
        co_await t.sleep(1ms);
        co_await anyOf(shared, t.sleep(4ms));
        CATCH_CHECK(t.now() == 5ms);
    };

    co_await allOf(first, second);
}

CORRAL_TEST_CASE("shared-cancel-wait") {
    CATCH_SECTION("int") {
        auto shared = Shared([&]() -> Task<int> {
            co_await t.sleep(5ms, uninterruptible);
            co_await t.sleep(5ms);
            co_return 42;
        });

        co_await allOf(anyOf(shared, t.sleep(3ms)), [&]() -> Task<> {
            co_await t.sleep(4ms);
            auto res = co_await shared.asOptional();
            CATCH_CHECK(!res);
        });
    }

    CATCH_SECTION("void") {
        auto shared = Shared([&]() -> Task<> {
            co_await t.sleep(5ms, uninterruptible);
            co_await t.sleep(5ms);
        });

        co_await allOf(anyOf(shared, t.sleep(3ms)), [&]() -> Task<> {
            co_await t.sleep(4ms);
            auto res = co_await shared.asOptional();
            CATCH_CHECK(!res);
        });
    }
}

CORRAL_TEST_CASE("shared-cancel-self") {
    auto shared = Shared([&]() -> Task<> { co_await t.sleep(5ms); });
    auto parent = [&]() -> Task<void> { co_await shared; };
    co_await anyOf(parent(), parent());
}


//
// Try/catch blocks
//

#if __cpp_exceptions
CORRAL_TEST_CASE("try-smoke") {
    StageChecker stage;

    auto g3 = stage.requireOnExit(3);
    CORRAL_TRY {
        stage.require(0);
        auto g1 = stage.requireOnExit(1);
        co_await yield;
    }
    CORRAL_CATCH(std::exception & e) {
        CATCH_CHECK(!"should not reach here");
        co_await yield;
    }
    CORRAL_FINALLY {
        stage.require(2);
        co_await yield;
    };
}

CORRAL_TEST_CASE("try-no-macros") {
    StageChecker stage;
    auto g3 = stage.requireOnExit(3);
    // clang-format off
        co_await try_([&]() -> Task<> {
            stage.require(0);
            auto g1 = stage.requireOnExit(1);
            co_await yield;
        }).catch_([&](std::exception& e) -> Task<> {
            CATCH_CHECK(!"should not reach here");
            co_await yield;
        }).finally([&]() -> Task<> {
            stage.require(2);
            co_await yield;
        });
    // clang-format on
}

CORRAL_TEST_CASE("try-caught-exception") {
    StageChecker stage;
    auto g4 = stage.requireOnExit(4);
    CORRAL_TRY {
        stage.require(0);
        auto g1 = stage.requireOnExit(1);
        co_await t.sleep(1ms);
        throw std::runtime_error("test");
    }
    CORRAL_CATCH(std::exception & e) {
        stage.require(2);
        CATCH_CHECK(std::string(e.what()) == "test");
        co_await yield;
    }
    CORRAL_FINALLY {
        stage.require(3);
        co_await yield;
    };
}

CORRAL_TEST_CASE("try-multiple-catch-blocks") {
    StageChecker stage;
    auto g3 = stage.requireOnExit(3);
    CORRAL_TRY {
        stage.require(0);
        co_await t.sleep(1ms);
        throw std::runtime_error("test");
    }
    CORRAL_CATCH(std::logic_error & e) {
        CATCH_CHECK(!"should never reach here");
        co_await yield;
    }
    CORRAL_CATCH(std::runtime_error & e) {
        stage.require(1);
        CATCH_CHECK(std::string(e.what()) == "test");
        co_await yield;
    }
    CORRAL_CATCH(std::exception & e) {
        CATCH_CHECK(!"should never reach here");
        co_await yield;
    }
    CORRAL_FINALLY {
        stage.require(2);
        co_await yield;
    };
}

CORRAL_TEST_CASE("try-catch-all") {
    StageChecker stage;
    auto g2 = stage.requireOnExit(2);
    CORRAL_TRY {
        stage.require(0);
        co_await t.sleep(1ms);
        throw 42;
    }
    CORRAL_CATCH(std::exception & e) {
        CATCH_CHECK(!"should never reach here");
        co_await yield;
    }
    CORRAL_CATCH(Ellipsis) {
        stage.require(1);
        co_await yield;
    };
}

CORRAL_TEST_CASE("try-rethrow") {
    StageChecker stage;
    auto g4 = stage.requireOnExit(4);
    CORRAL_TRY {
        stage.require(0);
        co_await yield;
        throw std::runtime_error("test");
    }
    CORRAL_CATCH(Ellipsis) {
        try {
            stage.require(1);
            co_await rethrow;
        } catch (std::runtime_error& e) {
            stage.require(2);
            CATCH_CHECK(std::string(e.what()) == "test");
        }
        stage.require(3);
    };
}

CORRAL_TEST_CASE("try-rethrow-indirect-nursery") {
    StageChecker stage;
    auto g3 = stage.requireOnExit(3);
    try {
        CORRAL_TRY {
            stage.require(0);
            co_await yield;
            throw std::runtime_error("test");
        }
        CORRAL_CATCH(Ellipsis) {
            CORRAL_WITH_NURSERY(n) {
                n.start([&]() -> Task<> {
                    stage.require(1);
                    co_await rethrow;
                });
                co_return join;
            };
        };
    } catch (std::runtime_error& e) {
        stage.require(2);
        CATCH_CHECK(std::string(e.what()) == "test");
    }
}

CORRAL_TEST_CASE("try-rethrow-nested") {
    StageChecker stage;
    auto g4 = stage.requireOnExit(4);
    CORRAL_TRY {
        stage.require(0);
        co_await yield;
        throw std::runtime_error("test");
    }
    CORRAL_CATCH(Ellipsis) {
        stage.require(1);
        CORRAL_TRY {
            stage.require(2);
            co_await rethrow;
        }
        CORRAL_CATCH(std::runtime_error & e) {
            stage.require(3);
            CATCH_CHECK(std::string(e.what()) == "test");
            co_await yield;
        };
    };
}

CORRAL_TEST_CASE("try-no-finally-block") {
    StageChecker stage;
    auto g2 = stage.requireOnExit(2);
    CORRAL_TRY {
        stage.require(0);
        co_await t.sleep(1ms);
        throw std::runtime_error("test");
    }
    CORRAL_CATCH(std::exception & e) {
        stage.require(1);
        CATCH_CHECK(std::string(e.what()) == "test");
        co_await yield;
    };
}

CORRAL_TEST_CASE("try-no-finally-no-macros") {
    StageChecker stage;
    auto g2 = stage.requireOnExit(2);
    // clang-format off
        co_await try_([&]() -> Task<> {
            stage.require(0);
            co_await t.sleep(1ms);
            throw std::runtime_error("test");
        }).catch_([&](std::exception& e) -> Task<> {
            stage.require(1);
            CATCH_CHECK(std::string(e.what()) == "test");
            co_await yield;
        });
    // clang-format on
}

namespace {
struct ErrorTag {
    int tag = 42;
    virtual ~ErrorTag() = default;
};
// Catching this as `std::runtime_error&` binds to a base subobject at a
// nonzero offset, which exercises the base-class displacement handling in
// TryBlock::dispatchException().
struct TaggedError : ErrorTag, std::runtime_error {
    using std::runtime_error::runtime_error;
};
} // namespace

CORRAL_TEST_CASE("try-caught-exception-outlives-suspension") {
    // The exception object passed to the catch handler must remain valid
    // for the whole duration of the handler, not just until its first
    // suspension point.
    StageChecker stage;
    auto g3 = stage.requireOnExit(3);
    CORRAL_TRY {
        stage.require(0);
        co_await t.sleep(1ms);
        throw TaggedError("test");
    }
    CORRAL_CATCH(const std::runtime_error& e) {
        stage.require(1);
        CATCH_CHECK(std::string(e.what()) == "test");
        co_await t.sleep(1ms);
        CATCH_CHECK(std::string(e.what()) == "test");
        co_await t.sleep(1ms);
        CATCH_CHECK(dynamic_cast<const TaggedError&>(e).tag == 42);
        stage.require(2);
    };
}

CORRAL_TEST_CASE("try-caught-exception-outlives-suspension-no-macros") {
    StageChecker stage;
    auto g3 = stage.requireOnExit(3);
    // clang-format off
    co_await try_([&]() -> Task<> {
        stage.require(0);
        co_await t.sleep(1ms);
        throw TaggedError("test");
    }).catch_([&](const std::exception& e) -> Task<> {
        stage.require(1);
        co_await t.sleep(1ms);
        CATCH_CHECK(std::string(e.what()) == "test");
        CATCH_CHECK(dynamic_cast<const TaggedError&>(e).tag == 42);
        stage.require(2);
    });
    // clang-format on
}

CORRAL_TEST_CASE("try-uncaught-exception") {
    StageChecker stage;
    auto g4 = stage.requireOnExit(4);
    try {
        CORRAL_TRY {
            stage.require(0);
            auto g1 = stage.requireOnExit(1);
            co_await t.sleep(1ms);
            throw std::runtime_error("test");
        }
        CORRAL_FINALLY {
            stage.require(2);
            co_await yield;
        };
    } catch (std::exception&) { stage.require(3); }
}

CORRAL_TEST_CASE("try-reraised") {
    StageChecker stage;
    auto g4 = stage.requireOnExit(4);
    std::exception* ex = nullptr;
    try {
        CORRAL_TRY {
            stage.require(0);
            co_await t.sleep(1ms);
            throw std::runtime_error("test");
        }
        CORRAL_CATCH(std::exception & e) {
            stage.require(1);
            ex = &e;
            co_await rethrow;
        }
        CORRAL_FINALLY {
            stage.require(2);
            co_await yield;
        };
    } catch (std::runtime_error& e) {
        stage.require(3);
#ifndef _MSC_VER
        // On the MSVC ABI, every rethrow_exception() throws a fresh copy
        // of the exception object, so identity is not preserved there.
        CATCH_CHECK(ex == &e);
#endif
        CATCH_CHECK(std::string(e.what()) == "test");
    }
}

CORRAL_TEST_CASE("try-raised-different") {
    StageChecker stage;
    auto g4 = stage.requireOnExit(4);
    try {
        CORRAL_TRY {
            stage.require(0);
            co_await t.sleep(1ms);
            throw std::runtime_error("test1");
        }
        CORRAL_CATCH(std::exception & e) {
            stage.require(1);
            co_await t.sleep(1ms);
            throw std::logic_error("test2");
        }
        CORRAL_FINALLY {
            stage.require(2);
            co_await yield;
        };
    } catch (std::logic_error& e) {
        stage.require(3);
        CATCH_CHECK(std::string(e.what()) == "test2");
    }
}

CORRAL_TEST_CASE("try-sync-exception") {
    StageChecker stage;
    // Make sure finally block is executed even if try-block
    // is not a coroutine
    auto g4 = stage.requireOnExit(4);
    try {
        CORRAL_TRY {
            stage.require(0);
            auto g1 = stage.requireOnExit(1);
            throw std::runtime_error("test");
            // no co_return or co_await here
        }
        CORRAL_FINALLY {
            stage.require(2);
            co_await yield;
        };
    } catch (std::exception&) { stage.require(3); }
}

CORRAL_TEST_CASE("try-exc-catch-cancel") {
    // If the coroutine is cancelled in the catch clause,
    // the exception should not be rethrown out of the whole try-catch block.
    StageChecker stage;
    // Each section cancels its nursery, so each needs its own: cancelling a
    // shared one would end the test body before Catch reached the next one.
    CATCH_SECTION("without-finally") {
        CORRAL_WITH_NURSERY(n) {
            n.start([&]() -> Task<> {
                co_await t.sleep(3ms);
                stage.require(2);
                n.cancel();
            });

            auto g4 = stage.requireOnExit(4);
            CORRAL_TRY {
                co_await t.sleep(1ms);
                stage.require(0);
                throw std::runtime_error("test");
            }
            CORRAL_CATCH(const std::exception& e) {
                stage.require(1);
                auto g3 = stage.requireOnExit(3);

                co_await t.sleep(10ms); // cancellation happens here
                CORRAL_ASSERT_UNREACHABLE();
            };

            CORRAL_ASSERT_UNREACHABLE();
        };
    }

    CATCH_SECTION("with-finally") {
        CORRAL_WITH_NURSERY(n) {
            n.start([&]() -> Task<> {
                co_await t.sleep(3ms);
                stage.require(2);
                n.cancel();
            });

            auto g6 = stage.requireOnExit(6);
            CORRAL_TRY {
                co_await t.sleep(1ms);
                stage.require(0);
                throw std::runtime_error("test");
            }
            CORRAL_CATCH(const std::exception& e) {
                stage.require(1);
                auto g3 = stage.requireOnExit(3);

                co_await t.sleep(10ms); // cancellation happens here
                CORRAL_ASSERT_UNREACHABLE();
            }
            CORRAL_FINALLY {
                stage.require(4);
                co_await t.sleep(3ms);
                stage.require(5);
            };

            CORRAL_ASSERT_UNREACHABLE();
        };
    }
}

CORRAL_TEST_CASE("try-exc-finally-cancel") {
    // If the coroutine is cancelled in the finally-clause with an unhandled
    // exception, the finally-clause should run to completion,
    // and exception should be rethrown out of the try-block.
    StageChecker stage;
    CORRAL_WITH_NURSERY(n) {
        n.start([&]() -> Task<> {
            co_await t.sleep(3ms);
            stage.require(2);
            n.cancel();
        });

        try {
            CATCH_SECTION("without-catch") {
                auto g4 = stage.requireOnExit(4);
                CORRAL_TRY {
                    co_await t.sleep(1ms);
                    stage.require(0);
                    throw std::runtime_error("test");
                }
                CORRAL_FINALLY {
                    stage.require(1);
                    co_await t.sleep(10ms); // cancellation happens here
                    stage.require(3);
                };
                CATCH_CHECK(!"should not reach here");
            }

            CATCH_SECTION("with-throwing-catch") {
                auto g4 = stage.requireOnExit(4);
                CORRAL_TRY {
                    co_await t.sleep(1ms);
                    stage.require(0);
                    throw std::runtime_error("test2");
                }
                CORRAL_CATCH(const std::exception& e) {
                    co_await t.sleep(1ms);
                    throw std::runtime_error("test");
                }
                CORRAL_FINALLY {
                    stage.require(1);
                    co_await t.sleep(10ms); // cancellation happens here
                    stage.require(3);
                };
                CATCH_CHECK(!"should not reach here");
            }

        } catch (const std::exception& e) {
            stage.require(5);
            CATCH_CHECK(std::string(e.what()) == "test");
        }

        co_return cancel;
    };
}
#endif

CORRAL_TEST_CASE("try-cancel") {
    StageChecker stage;
    auto g5 = stage.requireOnExit(5);
    auto [_, done] = co_await anyOf(t.sleep(2ms), [&]() -> Task<> {
        CORRAL_TRY {
            stage.require(0);
            auto g1 = stage.requireOnExit(2);
            co_await untilCancelledAnd([&]() -> Task<> {
                stage.require(1);
                co_await t.sleep(1ms);
            });
        }
        CORRAL_FINALLY {
            stage.require(3);
            co_await t.sleep(1ms);
        };
    });
    CATCH_CHECK(!done);
    stage.require(4);
    CATCH_CHECK(t.now() == 4ms);
}

CORRAL_TEST_CASE("try-early-cancel") {
    StageChecker stage;
    auto g2 = stage.requireOnExit(2);
    CORRAL_WITH_NURSERY(n) {
        n.cancel();

        CORRAL_TRY {
            stage.require(0);
            co_await t.sleep(1ms);
        }
        CORRAL_FINALLY {
            stage.require(1);
            co_await t.sleep(1ms);
        };
        co_return join;
    };
    CATCH_CHECK(t.now() == 1ms);
}


//
// Sequence
//

CORRAL_TEST_CASE("seq-smoke") {
    co_await (t.sleep(2ms) | then([&] { return t.sleep(3ms); }));
    CATCH_CHECK(t.now() == 5ms);
}

CORRAL_TEST_CASE("seq-pass-value") {
    auto r = co_await (just(42) | then([](int v) { return just(v + 1); }));
    CATCH_CHECK(r == 43);
}

CORRAL_TEST_CASE("seq-pass-reference") {
    int arr[2] = {1, 2};
    auto r = co_await (just<int&>(arr[0]) |
                       then([](int& v) { return just(&v + 1); }));
    CATCH_CHECK(r == &arr[1]);
}

CORRAL_TEST_CASE("seq-pass-void") {
    co_await (noop() | then([] { return noop(); }));
}

// A Task<> constructed from noop() is ready up front and has no promise
// behind it, so the sequence must not hand it an executor.
CORRAL_TEST_CASE("seq-ready-task-first") {
    co_await (static_cast<Task<>>(noop()) |
              then([&]() -> Task<> { co_await t.sleep(1ms); }));
    CATCH_CHECK(t.now() == 1ms);
}

CORRAL_TEST_CASE("seq-task") {
    auto r = co_await ([]() -> Task<int> {
        co_return 42;
    } | then([](int v) -> Task<int> { co_return v + 1; }));
    CATCH_CHECK(r == 43);
}

#if __cpp_exceptions
CORRAL_TEST_CASE("seq-exception") {
    CATCH_SECTION("first") {
        CATCH_CHECK_THROWS(co_await ([]() -> Task<> {
            co_await yield;
            throw std::runtime_error("test");
        } | then([] { return just(42); })));
    }

    CATCH_SECTION("second-construction") {
        CATCH_CHECK_THROWS(co_await (just(42) | then([](int) -> Task<void> {
                                         throw std::runtime_error("test");
                                     })));
    }

    CATCH_SECTION("second-execution") {
        CATCH_CHECK_THROWS(co_await (just(42) | then([](int) -> Task<int> {
                                         co_await yield;
                                         throw std::runtime_error("test");
                                     })));
    }
}
#endif

CORRAL_TEST_CASE("seq-cancellation") {
    CATCH_SECTION("first") {
        auto [r, _] = co_await anyOf(t.sleep(3ms) | then([] {
                                         CATCH_CHECK(!"should not reach here");
                                         return noop();
                                     }),
                                     t.sleep(1ms));
        CATCH_CHECK(t.now() == 1ms);
        CATCH_CHECK(!r);
    }

    CATCH_SECTION("second") {
        auto [r, _] = co_await anyOf(
                t.sleep(1ms) | then([&t] { return t.sleep(3ms); }) | then([] {
                    CATCH_CHECK(!"should not reach here");
                    return noop();
                }),
                t.sleep(2ms));
        CATCH_CHECK(t.now() == 2ms);
        CATCH_CHECK(!r);
    }

    CATCH_SECTION("from-within") {
        Event evt;
        co_await anyOf(evt, t.sleep(1ms) | then([&] {
                                evt.trigger();
                                return t.sleep(3ms);
                            }));
    }
}

// The task which triggers the cancellation of its own anyOf() sibling gets
// cancelled at its next suspension point: the cancellation is propagated to
// its parent from within await_suspend(), and the parent (here, the second
// stage of a Sequence, or a try-block) is the one destroying the task frame.
// Destroying the frame before await_suspend() has returned is allowed by the
// standard, but clang 18 and earlier (at -O0 with UBSan null/alignment
// checks, which make it spill the handle returned by await_suspend() into
// the frame; the loop is essential for that) write to the frame after
// await_suspend() returns. So the frame must only be destroyed once the
// parent has been resumed through symmetric transfer, never from inside
// the task's await_suspend().
CORRAL_TEST_CASE("cancel-from-within-await-suspend") {
    ParkingLot done;
    int passes = 0;
    auto twice = [&]() -> Task<> {
        for (int pass = 0; pass < 2; ++pass) {
            ++passes;
            co_await yield;
            if (pass == 0) {
                done.unparkAll();
            }
        }
        CATCH_CHECK(!"should not reach here");
    };

    CATCH_SECTION("then") {
        auto [a, b] = co_await anyOf(done.park(),
                                     noop() | then([&] { return twice(); }));
        CATCH_CHECK(a);
        CATCH_CHECK(!b);
    }

    CATCH_SECTION("try") {
        auto [a, b] = co_await anyOf(
                done.park(),
                try_([&] { return twice(); }).finally([]() -> Task<> {
                    co_return;
                }));
        CATCH_CHECK(a);
        CATCH_CHECK(!b);
    }

    CATCH_CHECK(passes == 2);
}

CORRAL_TEST_CASE("seq-noncancellable") {
    CATCH_SECTION("first") {
        auto [r, _] = co_await anyOf(t.sleep(2ms, uninterruptible) |
                                             then([] { return just(42); }),
                                     t.sleep(1ms));
        CATCH_CHECK(t.now() == 2ms);
        CATCH_CHECK(*r == 42);
    }

    CATCH_SECTION("second") {
        auto [r, _] = co_await anyOf(t.sleep(1ms) | then([&t] {
                                         return t.sleep(3ms, uninterruptible);
                                     }),
                                     t.sleep(2ms));
        CATCH_CHECK(t.now() == 4ms);
        CATCH_CHECK(r);
    }

    CATCH_SECTION("early") {
        // The second awaitable is noncancellable, so should complete,
        // and the lambda should be invoked. However, as the awaitable
        // returned by the lambda is early-cancellable, it should not be
        // suspended on.
        bool started = false;
        auto [r, _] = co_await anyOf(t.sleep(2ms, uninterruptible) | then([&] {
                                         started = true;
                                         return t.sleep(2ms);
                                     }),
                                     t.sleep(1ms));
        CATCH_CHECK(t.now() == 2ms);
        CATCH_CHECK(started);
        CATCH_CHECK(!r);
    }
}

CORRAL_TEST_CASE("seq-lifetime") {
    Semaphore sem{1};
    co_await allOf(sem.lock() | then([&t] { return t.sleep(5ms); }),
                   [&]() -> Task<> {
                       co_await t.sleep(1ms);
                       auto lk = co_await sem.lock();
                       CATCH_CHECK(t.now() == 5ms);
                   });
}

CORRAL_TEST_CASE("seq-chaining") {
    CATCH_SECTION("lassoc") {
        auto r = co_await (just(42) | then([](int v) { return just(v + 1); }) |
                           then([](int v) { return just(v + 1); }));
        CATCH_CHECK(r == 44);
    }

    CATCH_SECTION("rassoc") {
        auto r =
                co_await (just(42) | (then([](int v) { return just(v + 1); }) |
                                      then([](int v) { return just(v + 1); })));
        CATCH_CHECK(r == 44);
    }
}

CORRAL_TEST_CASE("seq-qualifications") {
    LValueQualifiedImm lvqi;
    LValueQualified lvq;
    int r = co_await (noop() | then([&]() -> auto& { return lvqi; }));
    CATCH_CHECK(r == 42);
    r = co_await (noop() | then([] { return RValueQualifiedImm{}; }));
    CATCH_CHECK(r == 42);
    r = co_await (noop() | then([&]() -> auto& { return lvq; }));
    CATCH_CHECK(r == 42);
    r = co_await (noop() | then([] { return RValueQualified{}; }));
    CATCH_CHECK(r == 42);
}


//
// With
//

CORRAL_TEST_CASE("with-smoke") {
    StageChecker stage;
    int x = co_await with(
            [&](TaskStarted<int> started) -> Task<> {
                stage.require(0);
                co_await t.sleep(1ms);
                stage.require(1);
                started(42);
                co_await untilCancelledAnd([&]() -> Task<> {
                    stage.require(3);
                    co_await t.sleep(1ms);
                });
            },
            [&](int v) -> Task<int> {
                stage.require(2);
                CATCH_CHECK(v == 42);
                co_await t.sleep(1ms);
                co_return 43;
            });

    CATCH_CHECK(x == 43);
    stage.require(4);
    CATCH_CHECK(t.now() == 3ms);
}

// If a with-scope is cancelled, cancellation of the body happens first.
CORRAL_TEST_CASE("with-smoke-cancel") {
    StageChecker stage;
    CORRAL_WITH_NURSERY(n) {
        auto bg = [&](TaskStarted<> started) -> Task<> {
            stage.require(0);
            co_await t.sleep(1ms);
            stage.require(1);
            started();
            co_await untilCancelledAnd([&]() -> Task<> {
                stage.require(5);
                co_await t.sleep(1ms);
            });
        };
        CORRAL_WITH(bg) {
            CORRAL_TRY {
                stage.require(2);
                co_await t.sleep(1ms);
                n.cancel();
                co_await yield;
                CATCH_CHECK(!"should not be reached");
            }
            CORRAL_FINALLY {
                stage.require(3);
                co_await t.sleep(1ms);
                stage.require(4);
            };
        };

        CORRAL_ASSERT_UNREACHABLE();
    };
    stage.require(6);
    CATCH_CHECK(t.now() == 4ms);
}

// The first stage signals readiness immediately, before await_suspend() of the
// whole thing.
CORRAL_TEST_CASE("with-imm-ready") {
    StageChecker stage;
    co_await with(
            [&](TaskStarted<> started) {
                stage.require(0);
                started();
                return SuspendForever{};
            },
            [&]() -> Task<> {
                stage.require(1);
                co_await t.sleep(1ms);
            });
    stage.require(2);
}

// Same as above, but the second stage is also immediately ready.
CORRAL_TEST_CASE("with-both-imm-ready") {
    StageChecker stage;
    co_await with(
            [&](TaskStarted<> started) {
                stage.require(0);
                started();
                return SuspendForever{};
            },
            [&]() -> Task<> {
                stage.require(1);
                return noop();
            });
    stage.require(2);
}

// If with() executes pending cancellation, pending cancellation state
// propagates to the first stage, and the second stage never gets executed.
CORRAL_TEST_CASE("with-pending-cancel") {
    StageChecker stage;
    co_await anyOf(t.sleep(1ms),
                   with(
                           [&](TaskStarted<> started) -> Task<> {
                               stage.require(0);
                               co_await noncancellable(t.sleep(2ms));
                               stage.require(1);
                               started();
                               co_await suspendForever;
                           },
                           [&]() -> Task<> {
                               CATCH_CHECK(!"should not be reached");
                               return noop();
                           }));
    stage.require(2);
}

// If both arguments to with() are immediately-cancellable,
// so is with().
CORRAL_TEST_CASE("with-immediate-cancel") {
    co_await anyOf(t.sleep(1ms), [&]() -> Task<> {
        co_await noncancellable(t.sleep(2ms));
        co_await with(
                [&](TaskStarted<>) {
                    return t.sleep(1ms) | then([&]() -> Task<> {
                               CATCH_CHECK(!"should not be reached");
                               return noop();
                           });
                },
                [&]() {
                    CATCH_CHECK(!"should not be reached");
                    return t.sleep(1ms);
                });
    });
    CATCH_CHECK(t.now() == 2ms);
}

// If the enclosing task is *not* immediately-cancellable,
// neither is with().
CORRAL_TEST_CASE("with-immediate-cancel-rejected") {
    StageChecker stage;
    co_await anyOf(t.sleep(1ms), [&]() -> Task<> {
        co_await noncancellable(t.sleep(2ms));
        stage.require(0);
        co_await with(
                [&](TaskStarted<> started) -> Task<> {
                    co_await noncancellable(t.sleep(1ms));
                    stage.require(1);
                    co_await suspendForever;
                },
                [&]() -> Task<> {
                    CATCH_CHECK(!"should not be reached");
                    co_await t.sleep(1ms);
                });
    });
    stage.require(2);
    CATCH_CHECK(t.now() == 3ms);
}


// There has been a bug when external cancellation arriving between With's
// second stage completion and first stage completion led to With prematurely
// confirming cancellation.
CORRAL_TEST_CASE("with-complete-cancel") {
    StageChecker stage;
    co_await anyOf(
            [&]() -> Task<> {
                co_await t.sleep(2ms);
                stage.require(2);
            },
            with(
                    [&](TaskStarted<> started) -> Task<> {
                        stage.require(0);
                        started();
                        co_await noncancellable(t.sleep(3ms));
                        stage.require(3);
                        co_await yield; // cancellation point
                    },
                    [&]() -> Task<> {
                        stage.require(1);
                        co_await t.sleep(1ms);
                    }));
    CATCH_CHECK(t.now() == 3ms);
}

// A weird use case: readiness is signalled synchronously during first stage's
// cancellation (before await_cancel() returns).
CORRAL_TEST_CASE("with-ready-on-cancel") {
    StageChecker stage;
    co_await anyOf(
            t.sleep(1ms),
            with(
                    [&](TaskStarted<> started) {
                        stage.require(0);
                        return untilCancelledAnd(
                                noop() |
                                then([&stage,
                                      started = std::move(started)]() mutable {
                                    stage.require(1);
                                    started();
                                    return noop();
                                }));
                    },
                    [&]() -> Task<> {
                        CATCH_CHECK(!"should not be reached");
                        return noop();
                    }));
    stage.require(2);
}

//
// Miscellanea
//

CORRAL_TEST_CASE("run-on-cancel") {
    co_await anyOf(t.sleep(2ms), untilCancelledAnd(t.sleep(1ms)));
    CATCH_CHECK(t.now() == 3ms);
}

CORRAL_TEST_CASE("make-awaitable") {
    auto sleep = [&](std::chrono::milliseconds delay) {
        return makeAwaitable<TestEventLoop::Sleep</*Cancelable = */ true>>(
                std::ref(t), delay);
    };

    co_await anyOf(sleep(10ms), sleep(20ms));
    CATCH_CHECK(t.now() == 10ms);
}

} // namespace

CORRAL_TEST_CASE("shared-refused-early-cancel") {
    // An operation which declines early cancellation, and completes
    // as soon as it is started.
    struct Op {
        // Clang 15 cannot initialize an aggregate with parentheses
        explicit Op(bool& s) : started(s) {}

        bool& started;
        bool await_ready() const noexcept { return false; }
        bool await_early_cancel() noexcept { return false; }
        void await_suspend(Handle h) {
            started = true;
            h.resume();
        }
        bool await_cancel(Handle) noexcept { return false; }
        bool await_must_resume() const noexcept { return true; }
        void await_resume() { CATCH_CHECK(started); }
    };

    bool started = false;
    Shared<Op> shared{std::in_place, started};
    CORRAL_WITH_NURSERY(n) {
        n.cancel();
        co_await shared;
        co_return join;
    };
    CATCH_CHECK(started);
}

CORRAL_TEST_CASE("shared-join-while-cancelling") {
    // An operation which declines cancellation, and completes only
    // when the test resumes it.
    struct Op {
        explicit Op(Handle& h) : parent(h) {}

        Handle& parent;
        bool done = false;
        bool await_ready() const noexcept { return false; }
        bool await_early_cancel() noexcept { return false; }
        void await_suspend(Handle h) { parent = h; }
        bool await_cancel(Handle) noexcept { return false; }
        bool await_must_resume() const noexcept { return true; }
        int await_resume() {
            CATCH_CHECK(done);
            return 42;
        }
    };

    Handle parent;
    int received = 0;
    Shared<Op> shared{std::in_place, parent};
    CORRAL_WITH_NURSERY(n) {
        n.start([&]() -> Task<> {
            CORRAL_WITH_NURSERY(cancelled) {
                cancelled.cancel();
                co_await shared;
                co_return join;
            };
        });
        while (!parent) {
            co_await yield;
        }
        bool joining = false;
        n.start([&]() -> Task<> {
            joining = true;
            received = co_await shared;
        });
        while (!joining) {
            co_await yield;
        }
        CATCH_CHECK(received == 0);
        shared.get()->done = true;
        parent.resume();
        co_return join;
    };
    CATCH_CHECK(received == 42);
}
