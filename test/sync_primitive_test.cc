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

#include <functional>
#include <stdexcept>
#include <string>

#include "../corral/corral.h"
#include "TestEventLoop.h"
#include "helpers.h"

using namespace corral;
using namespace corral::testing;
using namespace std::chrono_literals;
using corral::detail::ScopeGuard;

#define CORRAL_TEST_CASE(...)                                                  \
    CORRAL_TEST_CASE_IMPL(TestEventLoop, t, __VA_ARGS__)

namespace {

CORRAL_TEST_CASE("event") {
    Event evt;
    auto task = [&]() -> Task<> {
        co_await evt;
        CATCH_CHECK(t.now() == 2ms);
        co_await evt;
        CATCH_CHECK(t.now() == 2ms);
    };
    auto trigger = [&]() -> Task<> {
        co_await t.sleep(2ms);
        evt.trigger();
    };
    co_await allOf(task, trigger);
}

CORRAL_TEST_CASE("event-destroyed-by-awaiter-it-woke") {
    Event evt;
    t.schedule(1ms, [&] { evt.trigger(); });
    co_await evt;
}

CORRAL_TEST_CASE("parking-lot") {
    ParkingLot pl;
    size_t running = 0;

    auto task = [&]() -> Task<> {
        co_await t.sleep(1ms);
        co_await pl.park();
        ++running;
    };

    CORRAL_WITH_NURSERY(nursery) {
        for (int i = 0; i != 5; ++i) {
            nursery.start(task);
        }
        CATCH_CHECK(pl.empty());
        co_await t.sleep(2ms);
        CATCH_CHECK(!pl.empty());
        CATCH_CHECK(running == 0);

        pl.unparkOne();
        co_await t.sleep(1ms);
        CATCH_CHECK(running == 1);

        pl.unparkOne();
        pl.unparkOne();
        co_await t.sleep(1ms);
        CATCH_CHECK(running == 3);

        pl.unparkAll();
        co_await t.sleep(1ms);
        CATCH_CHECK(running == 5);

        co_return join;
    };
}

CORRAL_TEST_CASE("semaphores") {
    CATCH_SECTION("smoke") {
        Semaphore sem(5);
        int concurrency = 0;
        auto worker = [&]() -> Task<> {
            auto lk = co_await sem.lock();
            ++concurrency;
            CATCH_CHECK(concurrency <= 5);
            co_await t.sleep(1ms);
            --concurrency;
        };
        CORRAL_WITH_NURSERY(nursery) {
            for (int i = 0; i != 20; ++i) {
                nursery.start(worker);
            }
            co_return join;
        };
        CATCH_CHECK(t.now() == 4ms);
        CATCH_CHECK(sem.value() == 5);
    }

    CATCH_SECTION("acquire-race") {
        Semaphore sem(1);
        // Both awaitables see the semaphore as available, but only
        // one can acquire it.
        co_await anyOf(t.sleep(2ms), allOf(sem.acquire(), sem.acquire()));
        CATCH_CHECK(t.now() == 2ms);
        CATCH_CHECK(sem.value() == 0);
    }

    CATCH_SECTION("acquire-release-race") {
        Semaphore sem(0);
        // Semaphore awaitable's await_ready() initially returns false,
        // but by the time its await_suspend() runs, the semaphore gets
        // a free resource, so acquire() should complete immediately.
        co_await allOf(
                [&]() -> Task<> {
                    sem.release();
                    return noop();
                },
                sem.acquire());
    }

    CATCH_SECTION("not-awaited-acquire") {
        Semaphore sem(1);
        // acquire() is short-circuited by an immediately-ready awaitable
        // and is not awaited, so semaphore's resource should not leak.
        auto [_, acquired] = co_await anyOf(Ready{}, sem.acquire());
        CATCH_CHECK(!acquired);
        CATCH_CHECK(sem.value() == 1);
    }
}

CORRAL_TEST_CASE("value") {
    Value<int> v{0};

    co_await allOf(
            [&]() -> Task<> {
                co_await until(v <= 0);
                CATCH_CHECK(t.now() == 0ms);

                auto [from, to] = co_await v.untilChanged();
                CATCH_CHECK(t.now() == 1ms);
                CATCH_CHECK(from == 0);
                CATCH_CHECK(to == 3);

                std::tie(from, to) = co_await v.untilChanged();
                // Should skip the 3->3 change
                CATCH_CHECK(t.now() == 3ms);
                CATCH_CHECK(from == 3);
                CATCH_CHECK(to == 4);

                to = co_await v.untilEquals(5);
                CATCH_CHECK(t.now() == 4ms);
                CATCH_CHECK(to == 5);
                CATCH_CHECK(v == 7);
            },
            [&]() -> Task<> {
                co_await t.sleep(1ms);
                v = 3;

                co_await t.sleep(1ms);
                v = 3;
                co_await t.sleep(1ms);
                ++v;

                co_await t.sleep(1ms);
                v = 7;
                v -= 2;
                v += 2;
            });

    CATCH_CHECK(t.now() == 4ms);

    Value<std::function<void()>> vf{};
    co_await allOf(
            [&]() -> Task<> {
                co_await t.sleep(1ms);
                vf = [] {};
                co_await t.sleep(2ms);
                vf = nullptr;
            },
            [&]() -> Task<> {
                co_await until(!!vf);
                CATCH_CHECK(t.now() == 5ms);

                co_await until(vf.isTrue()); // alternate syntax
                CATCH_CHECK(t.now() == 5ms);

                CATCH_CHECK(vf);
                CATCH_CHECK(vf.isTrue());

                co_await until(!vf);
                CATCH_CHECK(t.now() == 7ms);

                CATCH_CHECK(!vf);
                CATCH_CHECK(!vf.isTrue());
            });
}

CORRAL_TEST_CASE("value-lvalue-predicates") {
    Value<int> v{0};
    auto matchesOne = [](const int& value) { return value == 1; };
    auto changesFromOneToTwo = [](const int& from, const int& to) {
        return from == 1 && to == 2;
    };

    co_await allOf(
            [&]() -> Task<> {
                int r = co_await v.untilMatches(matchesOne);
                CATCH_CHECK(r == 1);
                auto [from, to] = co_await v.untilChanged(changesFromOneToTwo);
                CATCH_CHECK(from == 1);
                CATCH_CHECK(to == 2);
            },
            [&]() -> Task<> {
                v = 1;
                co_await yield;
                v = 2;
            });
    CATCH_CHECK(t.now() == 0ms);
}

CORRAL_TEST_CASE("value-nested-set-from-callback") {
    // Setting a Value from outside of a task (e.g. from an event loop
    // callback) resumes matching awaiters immediately. If one of them
    // changes the value again, awaiters which have not been notified
    // of the first change yet must still observe the second one.
    Value<int> v{0};
    bool sawTwo = false, sawOneToTwo = false;

    co_await anyOf(allOf(
                           [&]() -> Task<> {
                               co_await v.untilEquals(1);
                               v = 2;
                           },
                           [&]() -> Task<> {
                               // Matched the first change; should still yield
                               // the value it matched.
                               int value = co_await v.untilEquals(1);
                               CATCH_CHECK(value == 1);
                           },
                           [&]() -> Task<> {
                               int value = co_await v.untilEquals(2);
                               CATCH_CHECK(value == 2);
                               sawTwo = true;
                           },
                           [&]() -> Task<> {
                               auto [from, to] = co_await v.untilChanged(1, 2);
                               CATCH_CHECK(from == 1);
                               CATCH_CHECK(to == 2);
                               sawOneToTwo = true;
                           },
                           [&]() -> Task<> {
                               co_await yield;
                               t.schedule(1ms, [&] { v = 1; });
                           }),
                   t.sleep(5ms));

    CATCH_CHECK(sawTwo);
    CATCH_CHECK(sawOneToTwo);
    CATCH_CHECK(t.now() == 1ms);
}

CORRAL_TEST_CASE("value-changed-before-awaiter-suspends") {
    // The value starts matching after the awaitable is created,
    // but before it is awaited.
    Value<int> v{0};
    auto waiter = v.untilEquals(5);
    v = 5;
    bool resumed = false;
    co_await anyOf(
            [&]() -> Task<> {
                CATCH_CHECK(co_await std::move(waiter) == 5);
                resumed = true;
            },
            t.sleep(1ms));
    CATCH_CHECK(resumed);
}

#if __cpp_exceptions
CORRAL_TEST_CASE("value-throwing-predicate-before-awaiter-suspends") {
    Value<int> v{0};
    auto waiter = v.untilMatches([](int x) -> bool {
        if (x != 0) {
            throw std::runtime_error("test");
        }
        return false;
    });
    v = 5;

    bool thrown = false;
    try {
        co_await std::move(waiter);
    } catch (const std::runtime_error&) { thrown = true; }
    CATCH_CHECK(thrown);
}
#endif

CORRAL_TEST_CASE("value-predicate-cancels-awaiter") {
    // A predicate may cause other awaiters to be cancelled while the value
    // is being modified, including ones that have not been tested yet.
    Value<int> v{0};
    Nursery* other = nullptr;
    bool firstResumed = false, otherResumed = false;

    co_await allOf(
            [&]() -> Task<> {
                co_await v.untilMatches([&](int x) {
                    if (x == 1) {
                        other->cancel();
                    }
                    return x == 1;
                });
                firstResumed = true;
            },
            [&]() -> Task<> {
                CORRAL_WITH_NURSERY(n) {
                    other = &n;
                    n.start([&]() -> Task<> {
                        co_await v.untilEquals(1);
                        otherResumed = true;
                    });
                    co_return join;
                };
            },
            [&]() -> Task<> {
                co_await t.sleep(1ms);
                v = 1;
            });

    CATCH_CHECK(firstResumed);
    CATCH_CHECK(!otherResumed);
}

#if __cpp_exceptions
CORRAL_TEST_CASE("value-throwing-predicate") {
    // An exception thrown by a predicate is raised in the task awaiting it,
    // rather than from the modification of the value, and does not affect
    // other awaiters.
    Value<int> v{0};
    bool firstResumed = false, thrown = false, changeThrown = false;
    bool thirdResumed = false;

    co_await anyOf(
            allOf(
                    [&]() -> Task<> {
                        co_await v.untilEquals(1);
                        firstResumed = true;
                    },
                    [&]() -> Task<> {
                        try {
                            co_await v.untilMatches([](int x) -> bool {
                                if (x == 1) {
                                    throw std::runtime_error("test");
                                }
                                return false;
                            });
                        } catch (const std::runtime_error&) { thrown = true; }
                    },
                    [&]() -> Task<> {
                        try {
                            co_await v.untilChanged([](int, int to) -> bool {
                                if (to == 1) {
                                    throw std::runtime_error("test");
                                }
                                return false;
                            });
                        } catch (const std::runtime_error&) {
                            changeThrown = true;
                        }
                    },
                    [&]() -> Task<> {
                        co_await v.untilEquals(2);
                        thirdResumed = true;
                    },
                    [&]() -> Task<> {
                        co_await yield;
                        // Resumes the awaiters synchronously; the exception
                        // must not escape into the event loop.
                        t.schedule(1ms, [&] { v = 1; });
                        co_await t.sleep(2ms);
                        CATCH_CHECK(v == 1);
                        v = 2;
                    }),
            t.sleep(5ms));

    CATCH_CHECK(firstResumed);
    CATCH_CHECK(thrown);
    CATCH_CHECK(changeThrown);
    CATCH_CHECK(thirdResumed);
}

CORRAL_TEST_CASE("value-throwing-comparison") {
    struct ThrowingInt {
        int x;
        bool operator==(const ThrowingInt& other) const {
            if (x == 1) {
                throw std::runtime_error("test");
            }
            return x == other.x;
        }
    };
    Value<ThrowingInt> v{ThrowingInt{0}};
    bool thrown = false;

    co_await allOf(
            [&]() -> Task<> {
                try {
                    co_await until(v == ThrowingInt{2});
                } catch (const std::runtime_error&) { thrown = true; }
            },
            [&]() -> Task<> {
                co_await yield;
                v = ThrowingInt{1};
            });

    CATCH_CHECK(thrown);
}
#endif

} // namespace
