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

#include <concepts>
#include <functional>
#include <memory>
#include <utility>

#include "Executor.h"
#include "Nursery.h"
#include "Task.h"
#include "Value.h"
#include "concepts.h"
#include "detail/ScopeGuard.h"
#include "detail/Thread.h"
#include "run.h"
#include "utility.h"
#include "wait.h"

namespace corral {

/// Enters the Thread universe, running `co_await fn(args...)` in context
/// of a Thread object constructed around the current (system) thread
/// (accessible through `Thread::current()` while `fn` is running)
/// and a passed in event loop (which allows passing not-default-constructed
/// event loops).
///
/// Typically, in a program using `corral::Thread`s, there will be one
/// `corral::runThreaded(eventLoop, [&]() -> Task<void> { ... })`
/// in main() (instead of `corral::run()` in a single-threaded
/// but coroutine-based program).
template <class EventLoopT>
decltype(auto) runThreaded(EventLoopT&& eventLoop, auto&& fn, auto&&... args);


/// An event-loop-agnostic part of Thread API.
template <> class Thread<void> : public detail::ThreadDetail {
  public:
    static Thread* current() noexcept;
    bool isCurrent() const noexcept { return tls().thread == this; }

    //
    // Exchanging messages
    //

    /// Runs `co_await fn(args...)` on the target thread and returns the result
    /// (propagating any exceptions). The caller coroutine acts as a parent
    /// for the spawned coroutine; cancellation is propagated across threads.
    ///
    /// Note: `fn` and `args` are taken by a universal reference,
    /// and *not* decay-copied. This is typically fine if calling Thread::call()
    /// and co_await'ing the result happens in the same full expression.
    ///
    /// If isCurrent(), the AsyncMessage's await_*() methods call relevant
    /// awaitee's methods before they return.
    template <class... Args, std::invocable<Args...> Fn>
        requires(Awaitable<std::invoke_result_t<Fn, Args...>>)
    Awaitable auto call(Fn&& fn, Args&&... args);

    /// Runs `fn(args...)` (which must not yield an awaitable) on the target
    /// thread and returns the result (propagating any exceptions).
    /// The awaitable is noncancellable.
    ///
    /// Similar to the above, arguments are not decay-copied.
    template <class... Args, std::invocable<Args...> Fn>
        requires(!Awaitable<std::invoke_result_t<Fn, Args...>>)
    Awaitable auto call(Fn&& fn, Args&&... args);

    /// Same as above, but passes a CancelToken to the callable, which
    /// may use it to check for cancellation.
    template <class... Args, std::invocable<Args..., CancelToken> Fn>
        requires(!Awaitable<std::invoke_result_t<Fn, Args..., CancelToken>>)
    Awaitable auto call(Fn&& fn, Args&&... args);

    /// Schedules `fn(args...)` to run on the target thread, and returns
    /// immediately.
    ///
    /// If posting to the same thread, execution will be delayed through
    /// the current executor (if any; otherwise falls back to deferring
    /// execution through ThreadNotification), so the caller runs uninterrupted;
    /// `fn()` is *never* called inline before this returns.
    ///
    /// Regardless of the target thread, a non-degenerate ticket is required
    /// to post (see ThreadBarrier class below for details).
    ///
    /// Any errors returned (or thrown) from `fn()` will be propagated
    /// out of `ThreadBarrier::open()`, and cancel the barrier scope.
    /// Any subsequent errors will be lost.
    ///
    /// Unlike call(), this requires heap-allocating a message object
    /// to ship `fn` and `args` to the target thread.
    template <class ErrorPolicy, class... Args, std::invocable<Args...> Fn>
        requires(detail::convertible_to<
                         std::invoke_result_t<Fn, Args...>,
                         detail::PolicyReturnTypeFor<ErrorPolicy, void>> ||
                 std::is_void_v<std::invoke_result_t<Fn, Args...>>)
    void post(detail::ThreadBarrierTicket<ErrorPolicy> ticket,
              Fn fn,
              Args... args) noexcept;


    /// Calls `fn(args...)` with the executor set up, so any `post()` calls
    /// made by fn() or any of its callees will run more efficiently (without
    /// needing to defer through ThreadNotification).
    ///
    /// This is meant to be used for wrapping event handlers (like raw
    /// callbacks invoked by the event loop) which are unaware of Threads.
    ///
    /// Things (transitively) run through call() or post() will have executor
    /// context set up automatically, so enter() is not needed for them.
    template <class... Args, std::invocable<Args...> Fn>
        requires(std::is_void_v<std::invoke_result_t<Fn, Args...>>)
    static void enter(Fn&& fn, Args&&... args);


    //
    // Thread suspension
    //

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
    [[nodiscard]] static auto suspendAll() noexcept {
        return detail::ThreadRegistry::instance().suspendAll();
    }

    /// Same as above, but expressed as an async function.
    /// Once this completes, the calling thread can continue running
    /// asynchronous operations, but any messages posted to other threads will
    /// not arrive until the returned guard is destroyed.
    [[nodiscard]] static Awaitable auto asyncSuspendAll() noexcept {
        return detail::ThreadRegistry::instance().asyncSuspendAll();
    }

  protected:
    Thread() noexcept = default;
};


/// A thread equipped with an event loop and thus capable of running I/O-bound
/// tasks and/or passing messages between multiple Thread's.
template <class EventLoopT>
class alignas(64) Thread final : public Thread<void> {
  public:
    //
    // Construction
    //

#if CORRAL_HAS_MULTITHREADING
    /// Constructor: spawns a new thread and runs its event loop.
    /// Any arguments are forwarded to the EventLoopT constructor.
    explicit Thread(auto&&... eventLoopArgs);
#else
    // If multithreading is disabled, one can still call corral::runThreaded(),
    // post messages from the main thread to itself, or pass Thread::current()
    // to any function or object which takes a thread and runs on it
    // (which allows defining thread-affine objects and using them
    // in single-threaded applications), but no other threads can be created.
#endif

    /// Destructor: stops the event loop and joins the thread.
    ///
    /// The thread must not be in use; the completion of any call to
    /// call() or post() on a Thread (including awaiting the result of call()
    /// or closing the barrier used by post()) must be sequenced
    /// before the invocation of the Thread's destructor.
    ~Thread() { stop(*eventLoop_); }

    static Thread* current() noexcept;
    bool isCurrent() const noexcept { return Thread<void>::isCurrent(); }

    /// Returns a reference to the current thread's event loop.
    ///
    /// For safety reasons, other threads' event loops are not accessible
    /// (b/c event loops are typically not thread safe, and each event loop
    /// object is in use by the thread which owns it).
    static EventLoopT& currentEventLoop() { return *current()->eventLoop_; }

  private /*methods*/:
    explicit Thread(EventLoopT* eventLoop);

    void wakeUp() noexcept final {
        notify_.post(*eventLoop_, &detail::ThreadDetail::trampoline,
                     static_cast<detail::ThreadDetail*>(this));
    }

    static decltype(auto) runMain(EventLoopT& eventLoop,
                                  auto&& fn,
                                  auto&&... args);
    template <class EL>
    friend decltype(auto) corral::runThreaded(EL&&, auto&&, auto&&...);

  private:
    std::unique_ptr<EventLoopT> heldEventLoop_;
    EventLoopT* eventLoop_ = nullptr;
    ThreadNotification<EventLoopT> notify_;
};


/// A synchronization primitive which can be used to wait
/// for all posted messages to be delivered, thus bringing (to some degree)
/// structured concurrency approach to unidirectional message posting.
///
/// Without this primitive, a user code may have done something like
///
///    myObj->thread->post([myObj]{ myObj->doSomething(); });
///    delete myObj;
///
/// -- thus causing a likely use-after-free, protection from which would
/// require heavy use of weak pointers or shared_ptr<>s. However,
/// if all messages posted to an object employ the object's barrier,
/// and completion of barrier's run() is required before the object teardown:
///
///    ThreadBarrier<> barrier_;
///    Task<> MyObj::run() {
///        co_await barrier_.scope([&]() -> Task<> {
///            // ...wait for termination condition...
///        });
///        delete this;
///    }
///
/// then any `myObj->thread->post(myObj->barrier_.get(), ...)` is safe, and
/// the object is guaranteed to remain in scope until the message is handled.
///
/// In order to post() to a different thread, one needs to obtain a Ticket,
/// which can be requested from an opened ThreadBarrier. The barrier closes
/// after the associated async scope has been cancelled and all posted messages
/// have been delivered and processed; until then, more messages can be posted
/// through the barrier.
///
/// Semantically,
///     co_await barrier.scope([&]() -> Task<> {
///         thread->post(barrier.get(), fn);
///     });
/// is equivalent to
///     CORRAL_WITH(std::bind_front(corral::openNursery, std::ref(n))) {
///         n.start([&]() -> Task<> { co_await thread->call(fn); });
///     };
/// but much more efficient (no need for a supporting task, and no need
/// for another thread hop upon `fn` completion).
template <class ErrorPolicy /* = detail::DefaultErrorPolicy*/>
class ThreadBarrier : private detail::Noncopyable {
    friend Thread<void>;
    friend detail::ThreadBarrierTicket<ErrorPolicy>;
    template <class, class, class...>
    friend class detail::ThreadDetail::PostMessage;

    using Retval = detail::PolicyReturnTypeFor<ErrorPolicy, void>;

  public:
    ~ThreadBarrier()
        requires ApplicableErrorPolicy<ErrorPolicy, Retval>
    {}

    using Ticket = detail::ThreadBarrierTicket<ErrorPolicy>;

    /// Runs `co_await aw` in context of an open barrier.
    /// Upon cancellation, waits until all messages posted through
    /// this barrier make it to their target threads and processed there.
    ///
    /// After this completes, the barrier may be reused with a subsequent
    /// scope() call.
    template <class Aw>
    Task<Retval> scope(Aw&& aw)
        requires(Awaitable<Aw, Retval> || Awaitable<Aw, void>);

    /// Ref() the barrier and returns a Ticket valid for post()ing messages.
    /// May return a degenerate (default-constructed) Ticket if called
    /// while scope() is not running (note that it would be UB to try to use
    /// a degenerate ticket to post a message to another thread; it's up
    /// to the caller to ensure the validity of the ticket).
    ///
    /// Thread-safe; can be called from any thread.
    Ticket get() noexcept { return ref() ? Ticket(this) : Ticket(); }

  private /*methods*/:
    /// Raw, not RAII-guarded operations on the barrier.
    /// If the barrier is open, increases the refcount and returns true;
    /// `scope()` will not complete until the matching deref() call.
    /// Safe to call from any thread.
    bool ref() noexcept;
    void deref() noexcept;

    /// Records an error produced by a post()ed function, and arranges
    /// for the barrier to close (as if cancelled). May be called from
    /// any thread.
    void setError(Ticket ticket,
                  typename ErrorPolicy::ErrorType error) noexcept;

    /// Same as above, but can only be called from the owning thread.
    void doSetError(typename ErrorPolicy::ErrorType error) noexcept;

  private /*fields*/:
    static constexpr size_t Inactive = size_t(1) << (sizeof(size_t) * 8 - 1);

    Thread<>* thread_ = nullptr; // synchronized through refcount_
    std::atomic<size_t> refcount_{Inactive};

    // Variables below are only touched by the owning thread
    // (i.e. the one that opened the barrier).
    typename ErrorPolicy::ErrorType error_{};
    Value<uint32_t> flags_;

    static constexpr uint32_t HasError = 1;
    static constexpr uint32_t Done = 2;
};


/// A class coupling together Thread* and ThreadBarrier::Ticket,
/// to serve as a convenient one-object target for call() and post() alike.
///
/// Notes:
///   - any interaction with the class should happen from within Thread
///     universe (i.e. while runThreaded() is running).
///
///   - as long as a (non-degenerate) instance of ThreadPtr is alive,
///     a relevant ThreadBarrier scope won't complete. Beware
///     of possible deadlocks if retaining ThreadPtr's.
template <class ErrorPolicy = detail::DefaultErrorPolicy> class ThreadPtr {
    using Ticket = detail::ThreadBarrierTicket<ErrorPolicy>;

    Thread<>* thread_ = nullptr;
    Ticket ticket_;

  public:
    /// Constructs a degenerate ThreadPtr, invalid for call() or post().
    ThreadPtr() {}

    /// Constructs a ThreadPtr referring to the given thread and barrier.
    ThreadPtr(Thread<>& thread, Ticket ticket) noexcept
      : thread_(&thread), ticket_(std::move(ticket)) {}

    explicit operator bool() const noexcept { return thread_ != nullptr; }

    bool isCurrent() const noexcept { return thread_->isCurrent(); }

    /// See Thread::call() for description.
    Awaitable auto call(auto&& fn, auto&&... args) const {
        return thread_->call(std::forward<decltype(fn)>(fn),
                             std::forward<decltype(args)>(args)...);
    }

    /// See Thread::post() for description.
    void post(auto&& fn, auto&&... args) const& noexcept {
        thread_->post(ticket_, std::forward<decltype(fn)>(fn),
                      std::forward<decltype(args)>(args)...);
    }
    void post(auto&& fn, auto&&... args) && noexcept {
        thread_->post(std::move(ticket_), std::forward<decltype(fn)>(fn),
                      std::forward<decltype(args)>(args)...);
    }
};


/// A variant of thread-affine `std::coroutine_handle<>` which can be resume()'d
/// from any thread. Requires an in-progress `corral::runThreaded()`.
///
/// May be used as a building block for awaitables wrapping third-party
/// libraries which may report completion of asynchronous operations
/// in different threads than the one in which the operation was initiated
/// (like gRPC):
///
///     class MyAwaitable {
///         ThreadSafeHandle handle_;
///         Result result_;
///       public:
///         void await_suspend(std::coroutine_handle<> h) {
///             handle_ = h;
///             initiateThing(..., [this](Result r) {
///                 // may be called from any thread
///                 result_ = std::move(r);
///                 std::move(handle_).resume();
///             });
///         }
///     };
class ThreadSafeHandle final : private detail::ThreadDetail::Message,
                               private detail::Noncopyable {
  public:
    ThreadSafeHandle() = default;

    /// Binds `ThreadSafeHandle` to a coroutine_handle.
    /// Normally called from `await_suspend()`.
    ThreadSafeHandle& operator=(Handle h);

    /// Call `resume()` on the previously bound handle, performing the
    /// call on the thread where the handle was bound, and returns
    /// immediately.
    /// If this is the current thread, arranges resumption to happen
    /// soon; does not resume the handle inline.
    void resume() && noexcept { thread_->postSoon(this); }

  private:
    void execute() noexcept override;

  private:
    Thread<void>* thread_ = nullptr;
    Handle handle_;
};


// --------------------------------------------------------------------------------
// Implementation

/*static*/ inline Thread<void>* Thread<void>::current() noexcept {
    return static_cast<Thread<void>*>(tls().thread);
}

template <class EventLoopT>
/*static*/ Thread<EventLoopT>* Thread<EventLoopT>::current() noexcept {
    return tls().eventLoopType == detail::eventLoopTag<EventLoopT>()
                   ? static_cast<Thread*>(tls().thread)
                   : nullptr;
}


//
// Construction and teardown
//

template <class EventLoopT>
Thread<EventLoopT>::Thread(EventLoopT* eventLoop)
  : eventLoop_(eventLoop),
    notify_(*eventLoop,
            &detail::ThreadDetail::trampoline,
            static_cast<detail::ThreadDetail*>(this)) {}

#if CORRAL_HAS_MULTITHREADING
template <class EventLoopT>
Thread<EventLoopT>::Thread(auto&&... eventLoopArgs)
  : heldEventLoop_(std::make_unique<EventLoopT>(
            std::forward<decltype(eventLoopArgs)>(eventLoopArgs)...)),
    eventLoop_(heldEventLoop_.get()),
    notify_(*eventLoop_,
            &detail::ThreadDetail::trampoline,
            static_cast<detail::ThreadDetail*>(this)) {
    start(*eventLoop_);
}
#endif


template <class EventLoopT>
/*static*/ decltype(auto) Thread<EventLoopT>::runMain(EventLoopT& eventLoop,
                                                      auto&& fn,
                                                      auto&&... args) {
    using AwaitableT = std::invoke_result_t<decltype(fn), decltype(args)...>;
    using Ret = decltype(std::declval<detail::AwaiterType<AwaitableT>>()
                                 .await_resume());

    Thread th(&eventLoop);

    return corral::run(eventLoop, [&]() -> Task<Ret> {
        th.executor_ = co_await getExecutor();

        TLS prev = std::exchange(
                tls(),
                TLS{.thread = &th,
                    .eventLoopType = detail::eventLoopTag<EventLoopT>()});
        detail::ScopeGuard restoreTls([&] { tls() = prev; });
        auto reg = detail::ThreadRegistry::instance().registerThread(th);

        if constexpr (std::is_void_v<Ret>) {
            // gcc-15 disallows `co_return <void-expr>`
            co_await std::invoke(std::forward<decltype(fn)>(fn),
                                 std::forward<decltype(args)>(args)...);
        } else {
            co_return co_await std::invoke(
                    std::forward<decltype(fn)>(fn),
                    std::forward<decltype(args)>(args)...);
        }
    });
}

template <class EventLoopT>
decltype(auto) runThreaded(EventLoopT&& eventLoop, auto&& fn, auto&&... args) {
    return Thread<std::decay_t<EventLoopT>>::runMain(
            eventLoop, std::forward<decltype(fn)>(fn),
            std::forward<decltype(args)>(args)...);
}

//
// Exchanging messages
//

template <class... Args, std::invocable<Args...> Fn>
    requires(Awaitable<std::invoke_result_t<Fn, Args...>>)
Awaitable auto Thread<void>::call(Fn&& fn, Args&&... args) {
    return makeAwaitable<AsyncMessage<Fn, Args...>, Thread<>*, Fn&&, Args&&...>(
            this, std::forward<Fn>(fn), std::forward<Args>(args)...);
}

template <class... Args, std::invocable<Args...> Fn>
    requires(!Awaitable<std::invoke_result_t<Fn, Args...>>)
Awaitable auto Thread<void>::call(Fn&& fn, Args&&... args) {
    return makeAwaitable<
            SyncMessage<std::invoke_result_t<Fn, Args...>, Fn, Args...>,
            Thread<>*, Fn&&, Args&&...>(this, std::forward<Fn>(fn),
                                        std::forward<Args>(args)...);
}

template <class... Args, std::invocable<Args..., CancelToken> Fn>
    requires(!Awaitable<std::invoke_result_t<Fn, Args..., CancelToken>>)
Awaitable auto Thread<void>::call(Fn&& fn, Args&&... args) {
    return makeAwaitable<
            SyncMessage<std::invoke_result_t<Fn, Args..., CancelToken>, Fn,
                        Args...>,
            Thread<>*, Fn&&, Args&&...>(this, std::forward<Fn>(fn),
                                        std::forward<Args>(args)...);
}

template <class ErrorPolicy, class... Args, std::invocable<Args...> Fn>
    requires(detail::convertible_to<
                     std::invoke_result_t<Fn, Args...>,
                     detail::PolicyReturnTypeFor<ErrorPolicy, void>> ||
             std::is_void_v<std::invoke_result_t<Fn, Args...>>)
void Thread<void>::post(detail::ThreadBarrierTicket<ErrorPolicy> ticket,
                        Fn fn,
                        Args... args) noexcept {
    CORRAL_ASSERT(ticket && "posting across threads without a Ticket");
    postSoon(new PostMessage<ErrorPolicy, Fn, Args...>(
            std::move(ticket), std::forward<Fn>(fn),
            std::forward<Args>(args)...));
}

template <class... Args, std::invocable<Args...> Fn>
    requires(std::is_void_v<std::invoke_result_t<Fn, Args...>>)
/*static*/ void Thread<void>::enter(Fn&& fn, Args&&... args) {
    Thread<>* self = current();
    CORRAL_ASSERT(self != nullptr && "corral::runThreaded() not running?");

    detail::exception_ptr exception;
    auto invoke = [&] {
#if __cpp_exceptions
        try {
#endif
            std::invoke(std::forward<Fn>(fn), std::forward<Args>(args)...);
#if __cpp_exceptions
        } catch (...) { exception = std::current_exception(); }
#endif
    };

    Executor* executor = self->executor_;
    executor->schedule([&invoke]() noexcept { invoke(); });
    executor->drain();

    if (exception) {
        detail::rethrow_exception(exception);
    }
}

//
// ThreadBarrier
//

template <class ErrorPolicy>
template <class Aw>
auto ThreadBarrier<ErrorPolicy>::scope(Aw&& aw) -> Task<Retval>
    requires(Awaitable<Aw, Retval> || Awaitable<Aw, void>)
{
    error_ = {};
    flags_ = 0;
    thread_ = Thread<>::current();
    CORRAL_ASSERT(thread_ != nullptr && "corral::runThreaded() not running?");

    size_t v
            [[maybe_unused]] = refcount_.exchange(1, std::memory_order_release);
    CORRAL_ASSERT(v & Inactive);
    // Start the reference counter at 1 to mark the object as in use (and
    // therefore capable of post()ing through) until `aw` completes.

    detail::ScopeGuard guard([this] {
        CORRAL_ASSERT(refcount_.load(std::memory_order_relaxed) & Inactive);
        thread_ = nullptr;
    });

    auto [completed, _, __] = co_await annotate(
            "ThreadBarrier",
            anyOf( //
                    try_([&]() -> Task<void> {
#if __cpp_exceptions
                        try {
#endif
                            auto result = co_await std::forward<Aw>(aw);
                            if constexpr (!std::is_same_v<
                                                  detail::AwaitableReturnType<
                                                          Aw>,
                                                  detail::Void>) {
                                auto err = ErrorPolicy::unwrapError(
                                        std::move(result));
                                if (ErrorPolicy::hasError(err)) {
                                    doSetError(std::move(err));
                                }
                            }
#if __cpp_exceptions
                        } catch (...) {
                            doSetError(ErrorPolicy::fromCurrentException());
                        }
#endif
                    }).finally([&]() -> Task<void> {
                        deref();
                        return noop();
                    }),

                    // If the HasError flag becomes set, cancel `aw`...
                    until(flags_ & HasError),

                    // ...but don't return from `anyOf()`
                    // until the barries closes.
                    noncancellable(until(flags_ & Done))));

    if (ErrorPolicy::hasError(error_)) {
        co_return ErrorPolicy::wrapError(std::move(error_));
    } else {
        if (!completed) {
            co_await yield; // cancellation point
        }
        co_return ErrorPolicy::wrapValue();
    }
}

template <class ErrorPolicy> bool ThreadBarrier<ErrorPolicy>::ref() noexcept {
    size_t v = refcount_.fetch_add(1, std::memory_order_acquire);
    return !(v & Inactive);
}

template <class ErrorPolicy> void ThreadBarrier<ErrorPolicy>::deref() noexcept {
    struct DoneMessage final : public detail::ThreadDetail::Message {
        ThreadBarrier& barrier_;

        explicit DoneMessage(ThreadBarrier& barrier) : barrier_(barrier) {}

        void execute() noexcept override {
            ThreadBarrier& b = barrier_;
            delete this;
            b.flags_ |= Done;
        }
    };

    if (refcount_.fetch_sub(1, std::memory_order_acq_rel) > 1) {
        // Other references still remain
    } else if (size_t z = 0; !refcount_.compare_exchange_strong(
                       z, Inactive, std::memory_order_acq_rel)) {
        // Concurrent ref() succeeded
    } else {
        // Last reference dropped; shut down the barrier
        thread_->execSoon(new DoneMessage(*this));
    }
}

template <class ErrorPolicy>
void ThreadBarrier<ErrorPolicy>::setError(
        Ticket ticket, typename ErrorPolicy::ErrorType err) noexcept {
    struct ErrorMessage final : public detail::ThreadDetail::Message {
        typename ErrorPolicy::ErrorType error_;
        Ticket ticket_;

        ErrorMessage(typename ErrorPolicy::ErrorType err, Ticket ticket)
          : error_(std::move(err)), ticket_(std::move(ticket)) {}

        void execute() noexcept override {
            typename ErrorPolicy::ErrorType err = std::move(error_);
            Ticket ticket = std::move(ticket_);
            delete this;
            ticket.barrier()->doSetError(std::move(err));
        }
    };

    CORRAL_ASSERT(ticket && ticket.barrier() == this);
    thread_->execSoon(new ErrorMessage(std::move(err), std::move(ticket)));
}

template <class ErrorPolicy>
void ThreadBarrier<ErrorPolicy>::doSetError(
        typename ErrorPolicy::ErrorType err) noexcept {
    if (!(flags_ & HasError)) { // first error wins
        error_ = std::move(err);
        flags_ |= HasError;
    }
}


//
// ThreadSafeHandle
//

inline ThreadSafeHandle& ThreadSafeHandle::operator=(Handle h) {
    thread_ = Thread<void>::current();
    CORRAL_ASSERT(thread_ != nullptr && "corral::runThreaded() not running?");
    handle_ = h;
    return *this;
}

inline void ThreadSafeHandle::execute() noexcept {
    thread_ = nullptr;
    std::exchange(handle_, Handle{}).resume();
}


} // namespace corral
