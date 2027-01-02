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

#include "config.h"

#if __cpp_exceptions

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <random>
#include <thread>

#include "asio.h"

namespace corral::detail {
class ThreadTestAccess {
  public:
    template <class ThreadT> static bool isSuspended(ThreadT& th) {
        return th.isSuspended();
    };
};
} // namespace corral::detail

namespace {

using namespace std::chrono_literals;
using corral::Task;
using namespace corral::testing;

using Thread = corral::Thread<boost::asio::io_context>;
using ThreadBarrier = corral::ThreadBarrier<>;

class ThreadFreezer {
  public:
    /// Freezes the current thread.
    /// Does not return until thaw() is called (on any thread).
    void freeze() {
        std::unique_lock<std::mutex> lock(mutex_);
        frozen_.notify_one();
        thawed_.wait(lock);
    }

    /// Freezes the specified thread.
    /// Co_returns after the target thread suspends on the condition variable.
    Task<void> freeze(Thread* th) {
        std::unique_lock<std::mutex> lock(mutex_);
        co_await th->call([this] {
            boost::asio::io_context& io = Thread::currentEventLoop();
            boost::asio::post(io, [this] { freeze(); });
        });
        frozen_.wait(lock);
    }

    void thaw() {
        std::lock_guard<std::mutex> lock(mutex_);
        thawed_.notify_one();
    }

  private:
    std::mutex mutex_;
    std::condition_variable frozen_;
    std::condition_variable thawed_;
};

template <class R, class P>
corral::Awaitable auto sleep(std::chrono::duration<R, P> delay) {
    return corral::sleepFor(Thread::currentEventLoop(), delay);
}

bool isSuspended(Thread& th) {
    return corral::detail::ThreadTestAccess::isSuspended(th);
}

auto now() {
    return std::chrono::steady_clock::now();
}

auto& reg() {
    return corral::detail::ThreadRegistry::instance();
}

#define UNTIL(cond)                                                            \
    ([&]() -> Task<void> {                                                     \
        auto deadline = now() + 6s;                                            \
        while (!(cond) && now() < deadline) {                                  \
            co_await sleep(10ms);                                              \
        }                                                                      \
        CATCH_REQUIRE(cond);                                                   \
    })

//
// Tests
//

static_assert(!std::is_copy_constructible_v<corral::ThreadPool>);
static_assert(!std::is_copy_assignable_v<corral::ThreadPool>);

CORRAL_BOOST_ASIO_TEST_CASE("thread-smoke") {
    std::thread::id mainID = std::this_thread::get_id();
    Thread th;
    std::thread::id workerID = co_await th.call(
            [](int x) -> Task<std::thread::id> {
                co_await sleep(1ms);
                CATCH_CHECK(x == 42);
                co_return std::this_thread::get_id();
            },
            42);
    CATCH_CHECK(workerID != mainID);

    // Calling a non-asynchronous function
    std::thread::id id2 =
            co_await th.call([] { return std::this_thread::get_id(); });
    CATCH_CHECK(id2 == workerID);
}

// Scope guards run in the same thread that they were created in.
CORRAL_BOOST_ASIO_TEST_CASE("thread-scope-guards") {
    Thread th;
    std::thread::id thid;
    co_await th.call([&]() -> Task<> {
        thid = std::this_thread::get_id();
        corral::detail::ScopeGuard guard(
                [&] { CATCH_CHECK(std::this_thread::get_id() == thid); });
        co_return;
    });
}

// Barrier scope does not complete until all enqueued message are processed.
CORRAL_BOOST_ASIO_TEST_CASE("thread-barrier") {
    Thread th;

    bool msgProcessed = false;
    ThreadFreezer freezer;
    ThreadBarrier barrier;
    bool barrierDone = false;

    CORRAL_WITH_NURSERY(n) {
        co_await freezer.freeze(&th);

        // This is not the intended way to spawn the barrier --
        // it's expressed the way it is to capture the moment of the barrier
        // teardown.
        co_await n.start([&](corral::TaskStarted<> started) -> Task<> {
            corral::detail::ScopeGuard guard([&] { barrierDone = true; });
            co_await barrier.scope([&]() -> Task<> {
                started();
                co_await corral::SuspendForever{};
            });
        });

        th.post(barrier.get(), [&] { msgProcessed = true; });
        n.cancel(); // trigger cancellation of the barrier
        co_await corral::noncancellable(sleep(100ms));
        CATCH_CHECK(barrier.get());
        CATCH_CHECK(!barrierDone);
        CATCH_CHECK(!msgProcessed);

        freezer.thaw();
        co_return corral::cancel;
    };

    CATCH_CHECK(msgProcessed);
    CATCH_CHECK(!barrier.get());
    CATCH_CHECK(barrierDone);
}

/// Messages can be post()ed through a barrier being cancelled.
CORRAL_BOOST_ASIO_TEST_CASE("thread-barrier-cancel-post") {
    Thread th;
    ThreadBarrier barrier;
    ThreadFreezer freezer;
    size_t counter = 0;

    std::thread::id thid =
            co_await th.call([&] { return std::this_thread::get_id(); });

    auto func = [&] {
        CATCH_CHECK(std::this_thread::get_id() == thid);
        ++counter;
    };

    CORRAL_WITH_NURSERY(n) {
        co_await n.start([&](corral::TaskStarted<> started) -> Task<> {
            co_await barrier.scope([&]() -> Task<> {
                started();
                co_await corral::SuspendForever{};
            });
        });

        th.post(barrier.get(), func);

        co_await freezer.freeze(&th);
        th.post(barrier.get(), func);
        n.cancel(); // trigger cancellation of the barrier

        CATCH_CHECK(barrier.get()); // the barrier must remain available

        th.post(barrier.get(), func);
        freezer.thaw();

        co_return corral::cancel;
    };
    CATCH_CHECK(counter == 3);
}

/// After `ThreadBarrier::scope()` completes, the barrier can be reused.
CORRAL_BOOST_ASIO_TEST_CASE("thread-barrier-reuse") {
    Thread th;
    ThreadBarrier barrier;
    size_t counter = 0;
    std::thread::id thid =
            co_await th.call([] { return std::this_thread::get_id(); });

    auto func = [&] {
        CATCH_CHECK(std::this_thread::get_id() == thid);
        ++counter;
    };

    co_await barrier.scope([&]() -> Task<> {
        co_await corral::yield;
        th.post(barrier.get(), func);
    });
    co_await barrier.scope([&]() -> Task<> {
        co_await corral::yield;
        th.post(barrier.get(), func);
    });
    CATCH_CHECK(counter == 2);
}

// A thread can post tasks back to the main thread.
CORRAL_BOOST_ASIO_TEST_CASE("thread-backpost") {
    Thread th;
    Thread* main = Thread::current();
    int x = co_await th.call([main]() -> Task<int> {
        int y = co_await main->call([]() -> Task<int> {
            co_await sleep(1ms);
            co_return 5;
        });
        CATCH_CHECK(y == 5);
        co_return 7;
    });
    CATCH_CHECK(x == 7);
}

// A thread can post tasks to itself.
CORRAL_BOOST_ASIO_TEST_CASE("thread-selfpost") {
    Thread* self = Thread::current();
    ThreadBarrier barrier;

    int x = co_await self->call([]() -> Task<int> {
        co_await sleep(1ms);
        co_return 7;
    });
    CATCH_CHECK(x == 7);

    x = co_await self->call(std::plus<void>{}, 1, 2);
    CATCH_CHECK(x == 3);

    co_await barrier.scope([&]() -> Task<> {
        self->post(barrier.get(), [&x] { x = 11; });
        co_await corral::yield;
        CATCH_CHECK(x == 11);
    });
}

// Thread::post() decay-copies its arguments;
// `std::ref()` can be used to pass references explicitly.
CORRAL_BOOST_ASIO_TEST_CASE("thread-post-decay-copy") {
    Thread th;
    ThreadBarrier barrier;
    ThreadFreezer freezer;

    int x = 0;
    co_await barrier.scope([&]() -> Task<> {
        co_await freezer.freeze(&th);
        {
            corral::testing::LifetimeTracked var;
            th.post(
                    barrier.get(),
                    [&](corral::testing::LifetimeTracked v, int& i) {
                        v.assertValid();
                        CATCH_CHECK(&i == &x);
                    },
                    var, std::ref(x));
        }
        freezer.thaw();
    });
}

// Thread::post() to the same thread does not interrupt the caller.
CORRAL_BOOST_ASIO_TEST_CASE("thread-selfpost-uninterrupted") {
    int stage = 0;
    Thread* self = Thread::current();
    ThreadBarrier barrier;

    co_await barrier.scope([&]() -> Task<> {
        self->post(barrier.get(), [&] {
            CATCH_CHECK(stage == 1);
            stage = 2;
        });
        CATCH_CHECK(stage == 0);
        stage = 1;

        co_await corral::yield;
        CATCH_CHECK(stage == 2);
    });
}

// Exception raised from Thread::post() is propagated out of the barrier.
CORRAL_BOOST_ASIO_TEST_CASE("thread-post-exception") {
    Thread th;
    ThreadBarrier barrier;

    try {
        co_await barrier.scope([&]() -> Task<> {
            co_await corral::yield;
            th.post(barrier.get(), [] { throw std::runtime_error("fail"); });
            CATCH_SECTION("complete") {}
            CATCH_SECTION("suspend") {
                co_await corral::SuspendForever{};
            }
        });
        CATCH_CHECK(!"should not reach here");
    } catch (const std::runtime_error& e) {
        CATCH_CHECK(std::string(e.what()) == "fail");
    }
}

// Same as above, but for custom error policies.
CORRAL_BOOST_ASIO_TEST_CASE("thread-post-custom-error") {
    Thread th;
    corral::ThreadBarrier<MyErrorPolicy> barrier;

    MyResult<void> res = co_await barrier.scope([&]() -> Task<MyResult<void>> {
        th.post(barrier.get(), []() -> MyResult<void> { return MyError{42}; });
        th.post(barrier.get(), [] {}); // void-returning lambdas
                                       // can also be posted
        CATCH_SECTION("complete") {}
        CATCH_SECTION("suspend") {
            co_await corral::SuspendForever{};
        }
        co_return OK;
    });
    CATCH_CHECK(!res);
    CATCH_CHECK(res.error().err == 42);
}

// Same as above, but with a void-returning block (so the error can only
// come from a post()ed function).
CORRAL_BOOST_ASIO_TEST_CASE("thread-post-custom-error-void-block") {
    Thread th;
    corral::ThreadBarrier<MyErrorPolicy> barrier;

    MyResult<void> res = co_await barrier.scope([&]() -> Task<> {
        th.post(barrier.get(), []() -> MyResult<void> { return MyError{42}; });
        co_await corral::SuspendForever{};
    });
    CATCH_CHECK(!res);
    CATCH_CHECK(res.error().err == 42);
}

// Exception raised from Thread::post() does not close the barrier prematurely.
CORRAL_BOOST_ASIO_TEST_CASE("thread-post-exc-no-early-close") {
    Thread th;
    ThreadBarrier barrier;
    std::atomic<bool> b{false};

    try {
        co_await barrier.scope([&]() -> Task<> {
            th.post(barrier.get(), [] { throw std::runtime_error("fail"); });
            // give the exception some time to arrive
            co_await corral::noncancellable(sleep(100ms));

            // we're still within the scope, so the barrier must remain open
            auto t = barrier.get();
            CATCH_REQUIRE(t);
            th.post(std::move(t), [&] { b = true; });
            while (!b) {}
        });
        CATCH_CHECK(!"should not reach here");
    } catch (const std::runtime_error& e) {
        CATCH_CHECK(std::string(e.what()) == "fail");
    }
}

// Cancellation requests are propagated across threads.
CORRAL_BOOST_ASIO_TEST_CASE("thread-cancel") {
    Thread th;

    corral::Event evt;
    Thread* main = Thread::current();
    auto [_, done] = co_await corral::anyOf(evt, th.call([&]() -> Task<> {
        co_await sleep(1ms);
        co_await main->call([&] { evt.trigger(); }); // trigger cancellation
        co_await corral::SuspendForever{};
    }));
    CATCH_CHECK(!done);
}

// AsyncMessage::await_cancel() can race with completion of the awaitable
// in the other thread.
CORRAL_BOOST_ASIO_TEST_CASE("thread-late-cancel") {
    Thread th;
    ThreadFreezer freezer;

    co_await corral::anyOf( //
            th.call([&]() -> Task<> {
                co_await sleep(1ms);
                freezer.freeze();
            }),
            sleep(10ms), corral::untilCancelledAnd([&]() -> Task<> {
                co_await sleep(10ms);
                freezer.thaw();
            }));
}

// Same as above, but for immediately ready awaitables
CORRAL_BOOST_ASIO_TEST_CASE("thread-late-cancel-imm-ready") {
    Thread th;
    ThreadFreezer freezer;

    co_await freezer.freeze(&th);
    co_await corral::anyOf(th.call([] { return corral::noop(); }), sleep(10ms),
                           corral::untilCancelledAnd([&]() -> Task<> {
                               co_await sleep(10ms);
                               freezer.thaw();
                           }));
}

/// A non-asynchronous argument to `Thread::call()` can take `CancelToken` and
/// use it to check for cancellation.
CORRAL_BOOST_ASIO_TEST_CASE("thread-nonasync-cancel") {
    Thread th;
    auto [_, done] = co_await corral::anyOf(
            sleep(100ms), th.call([](corral::CancelToken cxld) -> int {
                while (!cxld) {}
                return 42;
            }));
    CATCH_CHECK(!done);
}

/// Early-cancellation of non-asynchronous Thread::call() also works.
CORRAL_BOOST_ASIO_TEST_CASE("thread-nonasync-early-cancel") {
    Thread th;
    CORRAL_WITH_NURSERY(n) {
        n.cancel();
        co_await th.call([&](corral::CancelToken cxld) {
            CATCH_CHECK(static_cast<bool>(cxld));
        });
        co_return corral::join;
    };
}


CORRAL_BOOST_ASIO_TEST_CASE("thread-stress") {
    static constexpr int SubmissionCount = 10000;
    static constexpr int ThreadCount = 4;
    Thread threads[ThreadCount];
    ThreadBarrier barrier;
    std::atomic<long> inFlight{0};
    auto threadBody = [&](std::mt19937& rng) -> Task<> {
        CORRAL_WITH_NURSERY(n) {
            for (int i = 0; i != SubmissionCount; ++i) {
                Thread& dst = threads[std::uniform_int_distribution<int>{
                        0, ThreadCount - 1}(rng)];

                switch (std::uniform_int_distribution<int>{0, 4}(rng)) {
                    case 0: {
                        std::chrono::microseconds processTime{
                                std::uniform_int_distribution<int>{0,
                                                                   100}(rng)};
                        if (std::bernoulli_distribution{0.1}(rng)) {
                            processTime = 0us;
                        }

                        inFlight.fetch_add(1, std::memory_order_relaxed);
                        n.start([&, processTime]() -> Task<> {
                            co_await dst.call([&, processTime]() -> Task<> {
                                if (processTime > 0us) {
                                    co_await sleep(processTime);
                                }
                                inFlight.fetch_sub(1,
                                                   std::memory_order_relaxed);
                            });
                        });
                        break;
                    }

                    case 1:
                        inFlight.fetch_add(1, std::memory_order_relaxed);
                        n.start([&]() -> Task<> {
                            co_await dst.call([&] {
                                inFlight.fetch_sub(1,
                                                   std::memory_order_relaxed);
                            });
                        });
                        break;

                    case 2:
                        inFlight.fetch_add(1, std::memory_order_relaxed);
                        dst.post(barrier.get(), [&] {
                            inFlight.fetch_sub(1, std::memory_order_relaxed);
                        });
                        break;

                    case 3:
                        co_await sleep(0us);
                        break;

                    case 4: {
                        std::chrono::microseconds delay{
                                std::uniform_int_distribution<int>{0,
                                                                   100}(rng)};
                        co_await sleep(delay);
                        break;
                    }
                }
            }
            co_return corral::join;
        };
    };

    co_await barrier.scope([&]() -> Task<> {
        std::mt19937 rng{0};
        CORRAL_WITH_NURSERY(n) {
            for (Thread& th : threads) {
                n.start([&]() -> Task<> {
                    std::mt19937 localRng{rng()}; // each thread gets its
                                                  // own RNG
                    co_await th.call([&] { return threadBody(localRng); });
                });
            }
            co_return corral::join;
        };
    });

    CATCH_CHECK(inFlight.load(std::memory_order_relaxed) == 0);
}


//
// Suspension
//

// Smoke test: thread universe can be suspended upon request.
CORRAL_BOOST_ASIO_TEST_CASE("thread-suspend-smoke") {
    Thread th1, th2;
    co_await UNTIL(reg().threadCount() == 3);

    int doneTasks = 0;

    CORRAL_WITH_NURSERY(n) {
        auto sus = reg().suspendAll();
        CATCH_CHECK(isSuspended(th1));
        CATCH_CHECK(isSuspended(th2));

        for (Thread* th : {&th1, &th2}) {
            n.start([&, th]() -> Task<> {
                corral::detail::ScopeGuard guard([&] { ++doneTasks; });
                co_await th->call([] {});
            });
        }
        co_await UNTIL(doneTasks == 0);

        co_return corral::cancel;
    };

    CATCH_CHECK(doneTasks == 2);

    co_await corral::allOf(th1.call([] {}), th2.call([] {}));
    CATCH_CHECK(!isSuspended(th1));
    CATCH_CHECK(!isSuspended(th2));
}

// Trivial suspension (no threads other than the main thread)
// works and does not hang.
CORRAL_BOOST_ASIO_TEST_CASE("thread-suspend-empty") {
    CATCH_CHECK(reg().threadCount() == 1); // only the main thread
    auto _ = reg().suspendAll();
    co_return;
}

// Thread suspension can be requested from non-main thread.
CORRAL_BOOST_ASIO_TEST_CASE("thread-suspend-non-main") {
    Thread th, bg;
    Thread* main = Thread::current();
    co_await UNTIL(reg().threadCount() == 3);

    co_await th.call([&] {
        auto _ = reg().suspendAll();
        CATCH_CHECK(isSuspended(*main));
        CATCH_CHECK(isSuspended(bg));
        CATCH_CHECK(!isSuspended(th));
    });
}

// If a Thread gets created during in-progress suspension,
// it also gets suspended.
CORRAL_BOOST_ASIO_TEST_CASE("thread-suspend-ctor") {
    Thread spawner;
    ThreadFreezer freezer;
    std::optional<Thread> spawnee;
    std::mutex mtx; // keep tsan happy

    CORRAL_WITH_NURSERY(n) {
        n.start([&]() -> Task<> {
            co_await spawner.call([&] {
                freezer.freeze();
                std::lock_guard lk(mtx);
                spawnee.emplace();
            });
        });
        co_await sleep(10ms);

        co_await corral::anyOf(
                [&]() -> Task<> {
                    auto _ = co_await reg().asyncSuspendAll();
                    co_await corral::SuspendForever{};
                },
                [&]() -> Task<> {
                    co_await sleep(10ms);
                    CATCH_CHECK(!spawnee);
                    freezer.thaw();

                    co_await UNTIL([&] {
                        std::lock_guard lk(mtx);
                        return (spawnee && isSuspended(*spawnee));
                    }());
                });

        co_return corral::cancel;
    };
}

// Ditto for destruction
struct SuspendOnExitEventLoop {
    boost::asio::io_context io;
    std::mutex mtx;
    std::condition_variable cv;
    bool released = false;
};
} // namespace
template <> struct corral::EventLoopTraits<SuspendOnExitEventLoop> {
    using Base = EventLoopTraits<boost::asio::io_context>;

    static EventLoopID eventLoopID(SuspendOnExitEventLoop& p) {
        return Base::eventLoopID(p.io);
    }
    static void run(SuspendOnExitEventLoop& p) {
        std::unique_lock lock(p.mtx);
        Base::run(p.io);
        p.cv.wait(lock, [&] { return p.released; });
    }
    static void stop(SuspendOnExitEventLoop& p) { Base::stop(p.io); }
};
template <> struct corral::ThreadNotification<SuspendOnExitEventLoop> {
    corral::ThreadNotification<boost::asio::io_context> base;
    ThreadNotification(SuspendOnExitEventLoop& p, void (*fn)(void*), void* arg)
      : base(p.io, fn, arg) {}
    void post(SuspendOnExitEventLoop& p,
              void (*fn)(void*),
              void* arg) noexcept {
        base.post(p.io, fn, arg);
    }
};
namespace {

CORRAL_BOOST_ASIO_TEST_CASE("thread-suspend-dtor") {
    Thread bg;
    using TargetThread = corral::Thread<SuspendOnExitEventLoop>;
    std::optional<TargetThread> toDestroy(std::in_place);

    SuspendOnExitEventLoop* eventLoop = co_await toDestroy->call(
            [] { return &TargetThread::currentEventLoop(); });

    co_await UNTIL(reg().threadCount() == 3); // main, bg, toDestroy

    std::jthread destroyer([&] { toDestroy.reset(); });
    std::unique_lock lk(eventLoop->mtx); // wait until the event loop
                                         // suspends on its cv

    CORRAL_WITH_NURSERY(n) {
        n.start([&, lk = std::move(lk)]() -> Task<> {
            co_await sleep(10ms);
            CATCH_CHECK(reg().threadCount() == 3);
            eventLoop->released = true;
            eventLoop->cv.notify_one(); // complete thread destruction
        });

        auto _ = co_await reg().asyncSuspendAll();
        // This sends the suspend message in between the target thread
        // ceased to process any messages, but before it's actually destroyed.

        co_await UNTIL(reg().threadCount() == 2);

        co_return corral::cancel;
    };
}

// A parked Thread can be destroyed by another Thread, which cannot park
// while it is blocked in join().
CORRAL_BOOST_ASIO_TEST_CASE("thread-suspend-dtor-parked") {
    Thread bg;
    std::optional<Thread> toDestroy(std::in_place);
    ThreadBarrier barrier;
    bool suspended = false;
    std::atomic<bool> checked{false};
    co_await UNTIL(reg().threadCount() == 3);

    co_await barrier.scope([&]() -> Task<> {
        bg.post(barrier.get(), [&] {
            auto _ = reg().suspendAll();
            suspended = true;
            // If suspended too early, stay so until the main thread notices
            while (!checked) {
                std::this_thread::yield();
            }
        });

        // Keep the main thread from parking before it destroys the other one
        while (!isSuspended(*toDestroy)) {
            std::this_thread::yield();
        }
        toDestroy.reset();

        // The suspension must not complete until the main thread parks
        CATCH_CHECK(!reg().allSuspended());
        checked = true;
        co_return;
    });
    CATCH_CHECK(suspended);
}

// Same as above, but the threads get created during in-progress suspension,
// so they park before they start running their event loops.
CORRAL_BOOST_ASIO_TEST_CASE("thread-suspend-ctor-dtor") {
    Thread bg, parked;
    ThreadBarrier barrier;
    bool suspended = false;
    std::atomic<bool> checked{false};
    co_await UNTIL(reg().threadCount() == 3);

    co_await barrier.scope([&]() -> Task<> {
        bg.post(barrier.get(), [&] {
            auto _ = reg().suspendAll();
            suspended = true;
            // If suspended too early, stay so until the main thread notices
            while (!checked) {
                std::this_thread::yield();
            }
        });
        while (!isSuspended(parked)) {
            std::this_thread::yield();
        }

        {
            Thread th;
            while (!isSuspended(th)) {
                std::this_thread::yield();
            }
        }
        CATCH_CHECK(!reg().allSuspended());

        {
            Thread th; // may get destroyed before it parks
        }
        CATCH_CHECK(!reg().allSuspended());
        checked = true;
        co_return;
    });
    CATCH_CHECK(suspended);
}

// Once the suspension has completed, a Thread being destroyed
// stays parked until resumed.
CORRAL_BOOST_ASIO_TEST_CASE("thread-suspend-dtor-after-suspended") {
    std::optional<Thread> toDestroy(std::in_place);
    co_await UNTIL(reg().threadCount() == 2);

    std::atomic<bool> destroying{false};
    std::jthread destroyer; // joins after the threads are resumed
    auto _ = reg().suspendAll();
    destroyer = std::jthread([&] {
        destroying = true;
        toDestroy.reset();
    });
    co_await UNTIL(destroying);
    co_await sleep(50ms);
    CATCH_CHECK(reg().threadCount() == 2);
}


//
// CPUThreadPool
//

CORRAL_BOOST_ASIO_TEST_CASE("cpu-thread-pool") {
    corral::CpuThreadPool tp(io, 2);

    CATCH_SECTION("smoke-void") {
        std::atomic<bool> called = false;
        co_await tp.run([&] { called.store(true); });
        CATCH_CHECK(called.load());
    }

    CATCH_SECTION("smoke-value") {
        auto tid = co_await tp.run([] { return std::this_thread::get_id(); });
        CATCH_CHECK(tid != std::this_thread::get_id());
    }

    CATCH_SECTION("reference") {
        int x = 0;
        int& y = co_await tp.run([&x]() -> int& { return x; });
        CATCH_CHECK(&x == &y);

        int&& ry = co_await tp.run([&x]() -> int&& { return std::move(x); });
        CATCH_CHECK(&x == &ry);
    }

    CATCH_SECTION("exception") {
        CATCH_CHECK_THROWS_WITH(
                co_await tp.run([] { throw std::runtime_error("boo!"); }),
                Catch::Equals("boo!"));
    }

    CATCH_SECTION("cancellation-confirmed") {
        std::atomic<bool> confirmed{false};
        auto body = [&]() -> corral::Task<> {
            co_await tp.run([&](corral::ThreadPool::CancelToken cancelled) {
                while (!cancelled) {}
                confirmed = true;
            });
            CATCH_CHECK(!"should never reach here");
        };
        co_await corral::anyOf(body, corral::sleepFor(io, 1ms));
        CATCH_CHECK(confirmed.load());
    }

    CATCH_SECTION("cancellation-unconfirmed") {
        std::atomic<bool> cancelled{false};
        auto body = [&]() -> corral::Task<int> {
            int ret = co_await tp.run([&](corral::ThreadPool::CancelToken) {
                while (!cancelled.load(std::memory_order_relaxed)) {}
                return 42;
            });
            // Cancel token was not consumed, so this line should get executed
            co_return ret;
        };

        auto [ret, _] = co_await corral::anyOf(body, [&]() -> corral::Task<> {
            co_await corral::sleepFor(io, 1ms);
            cancelled = true;
        });
        CATCH_CHECK(ret == 42);
    }

    CATCH_SECTION("early-cancellation") {
        std::atomic<bool> called{false};
        co_await anyOf(std::suspend_never{}, tp.run([&] { called = true; }));
        CATCH_CHECK(!called.load());
    }
}

// A thread pool with zero threads runs tasks inline.
CORRAL_BOOST_ASIO_TEST_CASE("degenerate-cpu-thread-pool") {
    corral::CpuThreadPool tp(io, 0);

    CATCH_SECTION("smoke-void") {
        bool called = false;
        co_await tp.run([&] { called = true; });
        CATCH_CHECK(called);
    }

    CATCH_SECTION("smoke-value") {
        auto tid = co_await tp.run([] { return std::this_thread::get_id(); });
        CATCH_CHECK(tid == std::this_thread::get_id());
    }

    CATCH_SECTION("reference") {
        int x = 0;
        int& y = co_await tp.run([&x]() -> int& { return x; });
        CATCH_CHECK(&x == &y);

        int&& ry = co_await tp.run([&x]() -> int&& { return std::move(x); });
        CATCH_CHECK(&x == &ry);
    }

    CATCH_SECTION("exception") {
        CATCH_CHECK_THROWS_WITH(
                co_await tp.run([] { throw std::runtime_error("boo!"); }),
                Catch::Equals("boo!"));
    }

    CATCH_SECTION("early-cancellation") {
        std::atomic<bool> called{false};
        co_await anyOf(std::suspend_never{}, tp.run([&] { called = true; }));
        CATCH_CHECK(!called.load());
    }
}

CORRAL_BOOST_ASIO_TEST_CASE("cpu-thread-pool-stress") {
    corral::CpuThreadPool tp(io, 8);
    auto work = [](int length) {
        static std::atomic<uint32_t> threadID{0};
        static thread_local std::mt19937 rng{++threadID};
        // Draw from the engine directly: std::generate_canonical<double>()
        // does long double arithmetic per call, which is software-emulated
        // (and painfully slow) on aarch64.
        const uint32_t cutoff = rng.max() / length;
        uint64_t c = 0;
        while (rng() > cutoff) {
            ++c;
        }
        return c;
    };
    auto runStress = [&](int length, int count) -> corral::Task<uint64_t> {
        uint64_t ret = 0;
        corral::Semaphore sem{1000};
        CORRAL_WITH_NURSERY(n) {
            while (count--) {
                n.start([&sem, &ret, &work, &tp, length]() -> corral::Task<> {
                    auto lk = co_await sem.lock(); // limit concurrency
                    ret += co_await tp.run(work, length);
                });
            }
            co_return corral::join;
        };
        co_return ret;
    };

    CATCH_SECTION("short-tasks") {
        // These tasks run around 1us each
        co_await runStress(500, 100000);
    }
    CATCH_SECTION("long-tasks") {
        // These run around 100us each
        co_await runStress(50000, 1000);
    }
}

// Destroy the pool once all its tasks have completed, but keep the event
// loop running afterwards. Any completion notification still queued in the
// event loop at that point would be delivered to a dead pool (which ASan
// reports as heap-use-after-free). Repeated a few times to make the race
// likely to happen in each run.
CORRAL_BOOST_ASIO_TEST_CASE("cpu-thread-pool-destroy-then-keep-running") {
    for (int rep = 0; rep < 20; ++rep) {
        uint64_t ret = 0;
        {
            corral::CpuThreadPool tp(io, 8);
            corral::Semaphore sem{1000};
            CORRAL_WITH_NURSERY(n) {
                for (int count = 0; count < 20000; ++count) {
                    n.start([&sem, &ret, &tp]() -> corral::Task<> {
                        auto lk = co_await sem.lock();
                        ret += co_await tp.run([] { return uint64_t(1); });
                    });
                }
                co_return corral::join;
            };
        }
        CATCH_CHECK(ret == 20000);
        co_await corral::sleepFor(io, 5ms);
    }
}


//
// ThreadSafeHandle
//

// ThreadSafeHandle can be resumed from any thread, and resumes the parent
// on the correct thread
CORRAL_BOOST_ASIO_TEST_CASE("thread-safe-handle") {
    corral::ThreadSafeHandle handle;
    std::thread thr;

    auto thid = std::this_thread::get_id();
    co_await MockAwaitable{}.onSuspend([&](corral::Handle h) {
        handle = std::move(h);
        thr = std::thread([&] {
            std::this_thread::sleep_for(50ms);
            std::move(handle).resume();
        });
        return corral::noopHandle();
    });
    CATCH_CHECK(thid == std::this_thread::get_id());
    thr.join();
}

// Resuming a ThreadSafeHandle never resumes the coroutine inline
CORRAL_BOOST_ASIO_TEST_CASE("thread-safe-handle-no-inline-resume") {
    // use then() so coroutine's executors won't interfere
    corral::ThreadSafeHandle handle;
    StageChecker stage;

    co_await (MockAwaitable{}.onSuspend([&](corral::Handle h) {
        handle = h;
        stage.require(0);
        CATCH_SECTION("within-await-suspend") {
            std::move(handle).resume();
            stage.require(1);
        }
        CATCH_SECTION("from-raw-callback") {
            boost::asio::post(Thread::currentEventLoop(), [&] {
                std::move(handle).resume();
                stage.require(1);
            });
        }
        return corral::noopHandle();
    }) | corral::then([&] {
                  stage.require(2);
                  return corral::noop();
              }));
}

} // namespace

#endif // __cpp_exceptions
