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
#include <concepts>
#include <cstdint>
#include <memory>
#include <tuple>
#include <utility>

#include "../CancelToken.h"
#include "../Event.h"
#include "../Executor.h"
#include "../Task.h"
#include "../config.h"
#include "../defs.h"
#include "../utility.h"
#include "ScopeGuard.h"
#include "frames.h"
#include "platform.h"
#include "thread_common.h"
#include "utility.h"

#if CORRAL_HAS_MULTITHREADING
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_set>
#endif

#ifdef CORRAL_POSIX
#include <signal.h>
#endif


namespace corral {

template <class EventLoopT = void> class Thread;
template <class ErrorPolicy = detail::DefaultErrorPolicy> class ThreadBarrier;
class ThreadSafeHandle;

namespace detail {

class ThreadRegistry;
class ThreadTestAccess;
template <class ErrorPolicy> class ThreadBarrierTicket;


/// A unique per-type tag, used to identify event loop types without RTTI.
template <class T> struct EventLoopTagImpl {
    static constexpr char value = 0;
};
template <class T> const void* eventLoopTag() noexcept {
    return &EventLoopTagImpl<T>::value;
}


// A base class for Thread, coupling implementation details not meant
// for public use.
class ThreadDetail {
  protected /*types*/:
    class Message {
        Message* next_;
        virtual void execute() noexcept = 0;
        virtual void drop() noexcept {
            CORRAL_ASSERT(!"Thread message not handled");
        }

        friend ThreadDetail;
    };

    template <class Fn, class... Args> class AsyncMessage;
    template <class Ret, class Fn, class... Args> class SyncMessage;
    template <class ErrorPolicy, class Fn, class... Args> class PostMessage;

    template <class ErrorPolicy> friend class corral::ThreadBarrier;
    friend detail::ThreadRegistry;
    friend detail::ThreadTestAccess;
    friend corral::ThreadSafeHandle;

    struct TLS {
        ThreadDetail* thread = nullptr;
        const void* eventLoopType = nullptr;
    };

  protected /*methods*/:
    static TLS& tls() {
        CORRAL_THREAD_LOCAL TLS t;
        return t;
    }

    static ThreadDetail* current() noexcept { return tls().thread; }
    bool isCurrent() const noexcept { return tls().thread == this; }

    bool isSuspended() const noexcept {
        return suspended_.load(std::memory_order_relaxed);
    }

#if CORRAL_HAS_MULTITHREADING
    /// Spawns a new thread running the event loop.
    template <class EventLoopT> void start(EventLoopT& eventLoop);
#endif

    /// Stops the event loop (if any) and joins the thread; then drops
    /// any messages still remaining in the queue.
    template <class EventLoopT> void stop(EventLoopT& eventLoop);

    static void trampoline(void* arg) noexcept {
        static_cast<ThreadDetail*>(arg)->onEvent();
    }

    /// Enqueues the message to be execute()'d in the target thread.
    /// Never executes the message inline, even if the current thread
    /// is the target thread.
    void doPost(Message* msg) noexcept {
        Message* head = msgHead_.load(std::memory_order_relaxed);
        do {
            msg->next_ = head;
        } while (!msgHead_.compare_exchange_weak(head, msg,
                                                 std::memory_order_release,
                                                 std::memory_order_relaxed));

        if (head == nullptr) {
            wakeUp();
        }
    }

    /// Same as above, but in case of self-posting, may take advantage
    /// of this thread's executor to defer the message without the thread hop.
    /// Like doPost(), never executes the message inline.
    void postSoon(Message* msg) noexcept {
        if (!isCurrent()) { // posting across threads
            doPost(msg);
        } else if (executor_->wouldDefer()) {
            // An executor loop for this event loop is running right now
            // (we're inside a task step or Thread::enter()), so runSoon()
            // will queue the message rather than running it immediately.
            executor_->runSoon([msg]() noexcept { msg->execute(); });
        } else {
            // Called from a raw event loop callback (or a nested run() of
            // another event loop); runSoon() would execute inline,
            // so take the thread hop.
            doPost(msg);
        }
    }

    /// Same as above, but is allowed to execute() the message inline,
    /// if the current thread is the target thread.
    void execSoon(Message* msg) noexcept {
        if (isCurrent()) {
            msg->execute();
        } else {
            doPost(msg);
        }
    }

  private /*methods*/:
    virtual void wakeUp() noexcept = 0;

    /// Calls `processMsg()` for each message in the queue, in order
    /// in which messages were pushed.
    void processQueue(std::invocable<Message*> auto processMsg) noexcept {
        Message* queue = msgHead_.exchange(nullptr, std::memory_order_acquire);

        // Reverse the list to maintain FIFO order
        Message* prev = nullptr;
        while (queue) {
            Message* next = queue->next_;
            queue->next_ = prev;
            prev = queue;
            queue = next;
        }

        while (prev) {
            Message* next = prev->next_;
            processMsg(prev);
            prev = next;
        }
    }

    void onEvent() noexcept {
        processQueue([this](Message* msg) {
            executor_->schedule([msg]() noexcept { msg->execute(); });
        });
        executor_->drain();
    }

#if CORRAL_HAS_MULTITHREADING
    void scheduleSuspend() noexcept;
#endif

    template <class EventLoopT> struct StopMessage final : Message {
        EventLoopT* eventLoop;
        explicit StopMessage(EventLoopT* p) : eventLoop(p) {}
        void execute() noexcept override {
            EventLoopTraits<EventLoopT>::stop(*eventLoop);
        }
    };

  protected /*fields*/:
#if CORRAL_HAS_MULTITHREADING
    std::thread thread_;
#endif
    std::unique_ptr<Executor> heldExecutor_;
    Executor* executor_ = nullptr;
    std::atomic<Message*> msgHead_{nullptr};
    std::atomic<bool> suspended_{false};

#if CORRAL_HAS_MULTITHREADING
    // Set once stop() is about to join the thread; see
    // ThreadRegistry::beginExit(). Guarded by ThreadRegistry's mutex.
    bool exiting_ = false;
#endif
};


/// A reference to ref()'d ThreadBarrier, which deref()s it upon destruction.
template <class ErrorPolicy> class ThreadBarrierTicket {
  public:
    ThreadBarrierTicket() noexcept = default;

    ThreadBarrierTicket(const ThreadBarrierTicket& rhs) noexcept
      : barrier_(rhs.barrier_) {
        if (barrier_) {
            barrier_->ref();
            // Since we already hold a valid reference, this cannot fail.
        }
    }

    ThreadBarrierTicket(ThreadBarrierTicket&& rhs) noexcept
      : barrier_(std::exchange(rhs.barrier_, nullptr)) {}

    ThreadBarrierTicket& operator=(ThreadBarrierTicket rhs) noexcept {
        std::swap(barrier_, rhs.barrier_);
        return *this;
    }

    ~ThreadBarrierTicket() {
        if (barrier_) {
            barrier_->deref();
        }
    }

    ThreadBarrier<ErrorPolicy>* barrier() const noexcept { return barrier_; }
    explicit operator bool() const noexcept { return barrier_ != nullptr; }

  private:
    explicit ThreadBarrierTicket(ThreadBarrier<ErrorPolicy>* b) noexcept
      : barrier_(b) {}
    friend corral::ThreadBarrier<ErrorPolicy>;

  private:
    ThreadBarrier<ErrorPolicy>* barrier_ = nullptr;
};


//
// ThreadRegistry
//

#if CORRAL_HAS_MULTITHREADING

/// A registry of all live Threads, used to implement
/// Thread::suspendAll().
class ThreadRegistry {
    enum class State {
        Running,    // threads are free to run
        Suspending, // suspension in progress, waiting for threads to park
        Suspended,  // all threads (except the requester) are parked
    };

    /// A guard returned by suspendAll() and asyncSuspendAll(), which
    /// resumes all threads upon destruction.
    class ResumeGuard {
      public:
        ResumeGuard() noexcept = default;
        explicit ResumeGuard(ThreadRegistry* reg) noexcept : reg_(reg) {}
        ResumeGuard(ResumeGuard&& rhs) noexcept
          : reg_(std::exchange(rhs.reg_, nullptr)) {}
        ResumeGuard& operator=(ResumeGuard rhs) noexcept {
            std::swap(reg_, rhs.reg_);
            return *this;
        }
        ~ResumeGuard() {
            if (reg_) {
                reg_->resumeAll();
            }
        }

      private:
        ThreadRegistry* reg_ = nullptr;
    };

  public:
    static ThreadRegistry& instance() {
        static ThreadRegistry registry;
        return registry;
    }

    /// Adds a thread (which must be current thread) to the registry;
    /// counts as a suspension checkpoint.
    /// Returns a guard which de-registers the thread upon destruction.
    [[nodiscard]] auto registerThread(ThreadDetail& thread) noexcept {
        doAddThread(thread);
        return ScopeGuard(
                [&thread]() noexcept { instance().doRmThread(thread); });
    }

    /// Must be called before joining `thread`. If a suspension is in progress
    /// but has not completed yet, lets `thread` out of its suspension point,
    /// so it can handle the stop request and exit.
    ///
    /// Without this, suspension could deadlock: the joining thread would never
    /// reach its own suspension point, so the suspension would never complete,
    /// and `thread` would never be resumed.
    void beginExit(ThreadDetail& thread) noexcept;

    /// Parks all threads except the current one (this may include the main
    /// thread, if called from any other thread) in safe suspension points --
    /// not in the middle of handling any messages or reacting to any I/O
    /// events, thus giving the calling thread access to a consistent view
    /// of state of the entire program across all threads, without requiring
    /// any synchronization.
    ///
    /// Note that this is quite a costly operation, and should only be used
    /// in debug-related code (like dumping task tree across threads).
    ///
    /// Does not return until all threads have suspended.
    /// Returns a guard which resumes all threads upon destruction.
    [[nodiscard]] auto suspendAll() noexcept {
        std::unique_lock lk(mtx_);
        std::condition_variable cv;

        beginSuspendAll(
                lk,
                +[](void* arg) noexcept {
                    static_cast<std::condition_variable*>(arg)->notify_one();
                },
                &cv);
        cv.wait(lk, [&] { return state_ == State::Suspended; });
        return ResumeGuard(this);
    }

    /// Same as above, but expressed as an async function.
    /// Once this completes, the calling thread can continue running
    /// asynchronous operations, but any messages posted to other threads will
    /// not arrive until the returned guard is destroyed.
    Task<ResumeGuard> asyncSuspendAll() noexcept;

    // For testing purposes.
    size_t threadCount() noexcept {
        std::lock_guard lk(mtx_);
        return threads_.size();
    }
    bool allSuspended() noexcept {
        std::lock_guard lk(mtx_);
        return state_ == State::Suspended;
    }

  private:
    using Callback = void (*)(void*) noexcept;

    bool suspending() const noexcept { return state_ != State::Running; }

    static Task<ResumeGuard> doAsyncSuspendAll(ThreadRegistry* self);

    void doAddThread(ThreadDetail& thread) noexcept;
    void doRmThread(ThreadDetail& thread) noexcept;
    void doSuspendThread(ThreadDetail& thread) noexcept;

    void beginSuspendAll(std::unique_lock<std::mutex>&,
                         Callback continuation,
                         void* arg) noexcept;
    void completeSuspendAll(std::unique_lock<std::mutex>&) noexcept;
    void resumeAll() noexcept;

    /// Blocks the calling thread until the next resumeAll(), or until it needs
    /// to exit. The latter is only possible while the suspension is still in
    /// progress, so nobody relies on the thread being parked yet.
    void waitResumed(std::unique_lock<std::mutex>& lk,
                     ThreadDetail& thread) noexcept {
        uint64_t gen = resumeGeneration_;
        resume_.wait(lk, [&] {
            return resumeGeneration_ != gen ||
                   (thread.exiting_ && state_ == State::Suspending);
        });
        if (resumeGeneration_ == gen) {
            // Running again, so the suspension must not complete
            // until doRmThread().
            ++unsuspended_;
        }
    }

    friend ThreadDetail;

  private:
    std::unordered_set<ThreadDetail*> threads_;
    std::mutex mtx_;                 // guards all other members
    std::condition_variable resume_; // suspended threads wait on this
    uint64_t resumeGeneration_ = 0;  // bumped on each resumeAll()

    State state_ = State::Running;

    // Callback to run once suspension completes (if suspension in progress).
    Callback allSuspended_ = nullptr;
    void* allSuspendedArg_ = nullptr;

    // If suspension is in progress, this is the number of threads
    // that are still running (waiting to process the suspension request).
    size_t unsuspended_ = 0;
};

#else // !CORRAL_HAS_MULTITHREADING

/// A single-threaded stand-in for the above, exposing the same interface.
/// There are no other threads to suspend, so everything is trivial.
class ThreadRegistry {
    class NoopGuard {
      public:
        NoopGuard() noexcept = default;
        ~NoopGuard() {} // not trivial, to silence unused-variable warnings
    };

  public:
    static ThreadRegistry& instance() {
        static ThreadRegistry registry;
        return registry;
    }
    [[nodiscard]] auto registerThread(ThreadDetail& thread) noexcept {
        return NoopGuard{};
    }
    [[nodiscard]] auto suspendAll() noexcept { return NoopGuard{}; }
    Awaitable auto asyncSuspendAll() noexcept { return just(NoopGuard{}); }
};

#endif // CORRAL_HAS_MULTITHREADING


//
// ThreadDetail: starting, stopping and suspending
//

#if CORRAL_HAS_MULTITHREADING
template <class EventLoopT> void ThreadDetail::start(EventLoopT& eventLoop) {
    using Traits = EventLoopTraits<EventLoopT>;

    heldExecutor_ = std::make_unique<Executor>(Traits::eventLoopID(eventLoop),
                                               /*rootAwaitable = */ nullptr,
                                               Executor::Capacity::Default);
    executor_ = heldExecutor_.get();
    auto guard = blockSignals();
    thread_ = std::thread([this, &eventLoop] {
        tls() = TLS{.thread = this,
                    .eventLoopType = eventLoopTag<EventLoopT>()};
        auto reg = ThreadRegistry::instance().registerThread(*this);
        Traits::run(eventLoop);
    });
}
#endif

template <class EventLoopT>
void ThreadDetail::stop(EventLoopT& eventLoop [[maybe_unused]]) {
#if CORRAL_HAS_MULTITHREADING
    if (thread_.joinable()) {
        StopMessage<EventLoopT> msg(&eventLoop);
        // Note on message lifetime: since we do `thread_.join()`, the
        // message is going to be processed before the destructor returns,
        // so it can be stack-allocated.

        doPost(&msg);
        ThreadRegistry::instance().beginExit(*this);
        thread_.join();
    }
#endif

    processQueue([](Message* msg) { msg->drop(); });
}

#if CORRAL_HAS_MULTITHREADING

inline void ThreadDetail::scheduleSuspend() noexcept {
    struct SuspendMsg final : public Message {
        ThreadDetail* thread_;
        explicit SuspendMsg(ThreadDetail* thread) : thread_(thread) {}

        void execute() noexcept override {
            thread_->suspended_.store(true, std::memory_order_relaxed);
            ThreadRegistry::instance().doSuspendThread(*thread_);
            thread_->suspended_.store(false, std::memory_order_relaxed);
            delete this;
        }

        void drop() noexcept override {
            // This can legitimately happen if the thread was about to exit
            // when an external suspension event happened.
            delete this;
        }
    };

    doPost(new SuspendMsg(this));
}


//
// ThreadRegistry implementation
//

inline void ThreadRegistry::doAddThread(ThreadDetail& thread) noexcept {
    CORRAL_ASSERT(thread.isCurrent());
    std::unique_lock lk(mtx_);
    threads_.insert(&thread);

    if (suspending()) {
        thread.suspended_.store(true, std::memory_order_relaxed);
        waitResumed(lk, thread);
        thread.suspended_.store(false, std::memory_order_relaxed);
    }
}

inline void ThreadRegistry::doRmThread(ThreadDetail& thread) noexcept {
    std::unique_lock lk(mtx_);
    threads_.erase(&thread);
    if (state_ == State::Suspending && --unsuspended_ == 0) {
        completeSuspendAll(lk);
    }
}

inline void ThreadRegistry::beginExit(ThreadDetail& thread) noexcept {
    std::unique_lock lk(mtx_);
    thread.exiting_ = true;
    resume_.notify_all();
}

inline void ThreadRegistry::doSuspendThread(ThreadDetail& thread) noexcept {
    std::unique_lock lk(mtx_);
    if (!suspending()) {
        return; // stale suspension request
    }
    if (state_ == State::Suspending && --unsuspended_ == 0) {
        completeSuspendAll(lk);
    }
    waitResumed(lk, thread);
}

/// Tells all known threads to suspend (except the current one); calls
/// `continuation(arg)` once all threads have suspended. Continuation callback
/// may be called on any thread, or before this function returns.
///
/// May only be called when `mtx_` is locked.
inline void ThreadRegistry::beginSuspendAll(std::unique_lock<std::mutex>& lk,
                                            Callback continuation,
                                            void* arg) noexcept {
    CORRAL_ASSERT(!suspending() && "nested Thread suspension");
    state_ = State::Suspending;
    allSuspended_ = continuation;
    allSuspendedArg_ = arg;
    unsuspended_ = 0;

    for (ThreadDetail* thread : threads_) {
        if (!thread->isCurrent()) {
            ++unsuspended_;
            thread->scheduleSuspend();
        }
    }

    if (unsuspended_ == 0) {
        completeSuspendAll(lk);
    }
}

/// Called when the last known thread suspends, and calls the currently stored
/// continuation callback. May only be called when `mtx_` is locked.
inline void ThreadRegistry::completeSuspendAll(
        std::unique_lock<std::mutex>& lk) noexcept {
    CORRAL_ASSERT(state_ == State::Suspending);
    state_ = State::Suspended;
    Callback cb = std::exchange(allSuspended_, nullptr);
    void* arg = std::exchange(allSuspendedArg_, nullptr);
    cb(arg);
}

inline void ThreadRegistry::resumeAll() noexcept {
    std::unique_lock lk(mtx_);
    state_ = State::Running;
    ++resumeGeneration_;
    resume_.notify_all();
}

#endif // CORRAL_HAS_MULTITHREADING


//
// AsyncMessage
//

template <class Fn, class... Args>
class ThreadDetail::AsyncMessage final : public ThreadDetail::Message,
                                         private CoroutineFrame,
                                         private Noncopyable //
{
    using Awaitable = std::invoke_result_t<Fn, Args...>;
    using Awaiter = AwaiterType<Awaitable>;
    using Ret = decltype(std::declval<Awaiter>().await_resume());

    // Set by either thread in between execSoon(this) and execute().
    // If already set, execSoon() should not be called
    // (a subsequent execSoon() would overwrite next_).
    static constexpr const uintptr_t PostedBit = 1;

    // Set up by the target thread to denote that the child awaitable
    // has been constructed (and started, unless early-cancelled
    // or immediately await-ready).
    static constexpr const uintptr_t StartedBit = 2;

    // Set by await_{early,}_cancel() to request cancellation.
    // May or may not be accompanied with a execSoon() (see above).
    static constexpr const uintptr_t CancelRequestedBit = 4;

    // Set by the target thread when the cancellation request is proxied
    // to the child awaitable. This is used to determine whether
    // to invoke await_must_resume() upon completion.
    static constexpr const uintptr_t CancelledBit = 8;

    // Set by the target thread when the continuation has been invoked
    // (or cancellation completed synchronously), result fetched
    // (if applicable), and the child awaitable is destroyed.
    static constexpr const uintptr_t DoneBit = 16;

  public:
    AsyncMessage(ThreadDetail* target, Fn&& fn, Args&&... args)
      : fn_(std::forward<Fn>(fn)),
        args_(std::forward<Args>(args)...),
        caller_(ThreadDetail::current()),
        target_(target) //
    {
        CORRAL_ASSERT(caller_ != nullptr && "Thread::runMain() not running?");
    }

    ~AsyncMessage() {
        uintptr_t flags
                [[maybe_unused]] = flags_.load(std::memory_order_relaxed);
        CORRAL_ASSERT(flags == 0 || (flags & DoneBit));
    }

    bool await_ready() const noexcept { return false; }

    bool await_early_cancel() noexcept {
        flags_.fetch_or(CancelRequestedBit, std::memory_order_relaxed);
        return false;
    }

    void await_suspend(Handle parent) noexcept {
        parent_ = parent;
        flags_.fetch_or(PostedBit, std::memory_order_relaxed);
        target_->execSoon(this);
    }

    bool await_cancel(Handle) noexcept {
        uintptr_t fl = flags_.fetch_or(PostedBit | CancelRequestedBit,
                                       std::memory_order_relaxed);
        CORRAL_TSAN_ACQUIRE(&flags_);
        if (!(fl & PostedBit)) {
            target_->execSoon(this);
        }
        return false;
    }

    bool await_must_resume() const noexcept {
        CORRAL_ASSERT(caller_->isCurrent());
        CORRAL_ASSERT(result_.completed());
        return !result_.wasCancelled();
    }

    decltype(auto) await_resume() && {
        CORRAL_ASSERT(caller_->isCurrent());
        CORRAL_ASSERT(result_.completed());
        return std::move(result_).value();
    }

    void await_introspect(auto& c) const noexcept {
        c.node("AsyncMessage", this);
        uintptr_t fl = flags_.load(std::memory_order_relaxed);

        if (!target_->isCurrent() && !target_->isSuspended()) {
            c.footnote("<target thread not suspended>");
        } else if (fl & DoneBit) {
            c.footnote("<child complete>");
        } else if (!(fl & StartedBit)) {
            c.footnote("<child not started>");
        } else {
            c.child(held_.awaiter);
        }
    }

  private:
    void execute() noexcept override {
        // Note: the caller and target thread synchronize via doPost() which
        // does proper acquire/release (unless self-posting to the same thread,
        // in which case no synchronization is needed to begin with); so
        // `flags_` can be accessed with relaxed ordering. We do need atomicity,
        // though, so `std::atomic` is still required.

        CORRAL_TSAN_RELEASE(&flags_);
        uintptr_t fl = flags_.fetch_and(~PostedBit, std::memory_order_relaxed);
        // From this point, await_cancel() in the caller thread will do another
        // execSoon().

        if (!(fl & StartedBit)) {
            // the first execSoon(), kicking off the execution
            CORRAL_ASSERT(target_->isCurrent());
            flags_.fetch_or(StartedBit, std::memory_order_relaxed);
            this->resumeFn = +[](CoroutineFrame* frame) {
                static_cast<AsyncMessage*>(frame)->continuation();
            };

            new (&held_) HeldAwaitable(this);
            if (fl & CancelRequestedBit) {
                // This may happen in two cases: either await_early_cancel(),
                // or await_cancel() called before await_suspend()'s execSoon()
                // was handled. In either case, treat this as early
                // cancellation.
                flags_.fetch_or(CancelledBit, std::memory_order_relaxed);
                if (held_.awaiter.await_early_cancel()) {
                    markCancelled();
                    return;
                }
            }

            if (held_.awaiter.await_ready()) {
                if ((fl & CancelRequestedBit) &&
                    !held_.awaiter.await_must_resume()) {
                    markCancelled();
                } else {
                    storeResult();
                }
                return;
            }

            held_.awaiter.await_set_executor(target_->executor_);
            held_.awaiter.await_suspend(this->toHandle()).resume();

        } else if (fl & DoneBit) {
            if (caller_->isCurrent()) {
                parent_.resume();
            } else {
                // A late await_cancel() having arrived after the awaitable
                // already completed in the target thread. Post the completion
                // back to the caller.
                uintptr_t fl2 [[maybe_unused]] =
                        flags_.fetch_or(PostedBit, std::memory_order_relaxed);
                CORRAL_ASSERT(!(fl2 & PostedBit));
                caller_->execSoon(this);
            }

        } else { // execSoon() from await_cancel().
            CORRAL_ASSERT(target_->isCurrent());
            uintptr_t fl2 [[maybe_unused]] =
                    flags_.fetch_or(CancelledBit, std::memory_order_relaxed);
            CORRAL_ASSERT(fl2 & CancelRequestedBit);
            if (held_.awaiter.await_cancel(this->toHandle())) {
                markCancelled();
            }
        }
    }

    void storeResult() {
#if __cpp_exceptions
        try {
#endif
            result_.storeValue(std::move(held_.awaiter).await_resume());
#if __cpp_exceptions
        } catch (...) { result_.storeException(std::current_exception()); }
#endif
        held_.~HeldAwaitable();
        done();
    }

    void markCancelled() {
        held_.~HeldAwaitable();
        result_.markCancelled();
        done();
    }

    void done() {
        uintptr_t fl =
                flags_.fetch_or(DoneBit | PostedBit, std::memory_order_relaxed);
        CORRAL_ASSERT(fl & StartedBit);
        if (fl & PostedBit) {
            // A concurrent await_cancel() already posted us again to the target
            // thread. Wait until it's handled again before posting back to the
            // caller.
        } else {
            caller_->execSoon(this);
        }
    }

    void continuation() {
        uintptr_t fl = flags_.load(std::memory_order_relaxed);
        if ((fl & CancelledBit) && !held_.awaiter.await_must_resume()) {
            markCancelled();
        } else {
            storeResult();
        }
    }

  private:
    struct HeldAwaitable {
        Awaitable awaitable;
        SanitizedAwaiter<Awaitable> awaiter;

        explicit HeldAwaitable(AsyncMessage* msg)
          : awaitable(std::apply(std::forward<Fn>(msg->fn_),
                                 std::move(msg->args_))),
            awaiter(std::forward<Awaitable>(awaitable)) {}
    };

  private:
    Fn&& fn_;
    std::tuple<Args&&...> args_;
    std::atomic<uintptr_t> flags_{0};
    ThreadDetail* const caller_;
    ThreadDetail* const target_;
    Handle parent_ = noopHandle();
    Result<Ret> result_;

    union {
        HeldAwaitable held_; // valid if (flags_ & StartedBit)
                             //         && !(flags_ & DoneBit)
    };
};


//
// SyncMessage
//

template <class Ret, class Fn, class... Args>
class ThreadDetail::SyncMessage : public ThreadDetail::Message,
                                  private Noncopyable {
  public:
    explicit SyncMessage(ThreadDetail* target, Fn&& fn, Args&&... args)
      : caller_(ThreadDetail::current()),
        target_(target),
        fn_(std::forward<Fn>(fn)),
        args_(std::forward<Args>(args)...) //
    {
        CORRAL_ASSERT(caller_ != nullptr && "Thread::runMain() not running?");
    }

    bool await_ready() const noexcept { return false; }

    bool await_suspend(Handle parent) noexcept {
        if (target_ == caller_) {
            invoke();
            return false;
        } else {
            parent_ = parent;
            target_->execSoon(this);
            return true;
        }
    }

    Ret await_resume() { return std::move(ret_).value(); }

    bool await_early_cancel() noexcept {
        cancelState_.store(CancelState::Requested, std::memory_order_release);
        return false;
    }

    bool await_cancel(Handle) noexcept {
        cancelState_.store(CancelState::Requested, std::memory_order_release);
        return false;
    }

    bool await_must_resume() const noexcept {
        return cancelState_.load(std::memory_order_acquire) !=
               CancelState::Confirmed;
    }

  private:
    void execute() noexcept override {
        if (ret_.completed()) {
            CORRAL_ASSERT(ThreadDetail::current() == caller_);
            parent_.resume(); // destroys this
        } else {
            CORRAL_ASSERT(ThreadDetail::current() == target_);
            invoke();
            caller_->execSoon(this);
        }
    }

    void invoke() {
        auto impl = [this] {
            if constexpr (std::is_invocable_v<Fn, Args..., CancelToken>) {
                return std::apply(
                        [this](Args&&... args) {
                            return std::invoke(std::move(fn_),
                                               std::move(args)...,
                                               CancelToken{cancelState_});
                        },
                        std::move(args_));
            } else {
                return std::apply(std::move(fn_), std::move(args_));
            }
        };

#if __cpp_exceptions
        try {
#endif
            if constexpr (std::is_void_v<Ret>) {
                impl();
                ret_.storeValue(Void{});
            } else {
                ret_.storeValue(impl());
            }
#if __cpp_exceptions
        } catch (...) { ret_.storeException(std::current_exception()); }
#endif
    }

  private:
    ThreadDetail* caller_;
    ThreadDetail* target_;
    Result<Ret> ret_;
    Fn&& fn_;
    std::tuple<Args&&...> args_;
    Handle parent_;
    std::atomic<CancelState> cancelState_{CancelState::None};
};


//
// PostMessage
//

template <class ErrorPolicy, class Fn, class... Args>
class ThreadDetail::PostMessage final : public ThreadDetail::Message,
                                        private Noncopyable {
  public:
    /// Constructor.
    /// `ticket` is held (thus keeping the barrier open) until `execute()`
    /// completes.
    /// Unless error policy is Infallible, the ticket may also be used
    /// to ship the error back to the caller thread, and therefore must
    /// be valid (nonempty).
    PostMessage(ThreadBarrierTicket<ErrorPolicy> ticket,
                Fn&& fn,
                Args&&... args)
      : ticket_(std::move(ticket)),
        fn_(std::forward<Fn>(fn)),
        args_(std::forward<Args>(args)...) {}

  private:
    void execute() noexcept override {
        typename ErrorPolicy::ErrorType err{};
#if __cpp_exceptions
        try {
#endif
            if constexpr (std::is_void_v<std::invoke_result_t<Fn, Args...>>) {
                std::apply(std::move(fn_), std::move(args_));
            } else {
                err = ErrorPolicy::unwrapError(
                        std::apply(std::move(fn_), std::move(args_)));
            }
#if __cpp_exceptions
        } catch (...) { err = ErrorPolicy::fromCurrentException(); }
#endif

        ThreadBarrierTicket<ErrorPolicy> ticket = std::move(ticket_);
        delete this;

        if (ErrorPolicy::hasError(err)) {
            auto barrier = ticket.barrier();
            barrier->setError(std::move(ticket), std::move(err));
        }
    }

  private:
    ThreadBarrierTicket<ErrorPolicy> ticket_;
    CORRAL_NO_UNIQUE_ADDR Fn fn_;
    std::tuple<Args...> args_;

    friend corral::Thread<void>;
};


//
// ThreadRegistry::asyncSuspendAll() (requires PostMessage)
//

#if CORRAL_HAS_MULTITHREADING
inline Task<ThreadRegistry::ResumeGuard> ThreadRegistry::
        asyncSuspendAll() noexcept {
    Event evt;
    ThreadDetail* current = ThreadDetail::current();
    CORRAL_ASSERT(current != nullptr && "Thread::runMain() not running?");

    struct Ctx {
        ThreadDetail* thread;
        Event* evt;
    } ctx{current, &evt};

    {
        std::unique_lock lk(mtx_);
        beginSuspendAll(
                lk,
                +[](void* arg) noexcept {
                    // May run on any thread; ship the event trigger
                    // to the requesting thread.
                    Ctx* c = static_cast<Ctx*>(arg);
                    auto trigger = [evt = c->evt] { evt->trigger(); };
                    c->thread->execSoon(
                            new ThreadDetail::PostMessage<Infallible,
                                                          decltype(trigger)>(
                                    ThreadBarrierTicket<Infallible>{},
                                    std::move(trigger)));
                },
                &ctx);
    }
    co_await noncancellable(evt.get());
    co_return ResumeGuard(this);
}
#endif // CORRAL_HAS_MULTITHREADING


} // namespace detail
} // namespace corral
