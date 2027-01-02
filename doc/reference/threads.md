# Multithreading support

The facilities on this page are described in detail in the
[Multithreading](../guides/multithreading.md) guide.


## `runThreaded()`

```cpp
template<class EventLoopT>
decltype(auto) runThreaded(EventLoopT&& eventLoop, auto&& fn, auto&&... args);
```

Like [`run()`](core.md#run), but additionally wraps the calling system thread
into a `Thread<EventLoopT>` for the duration of the call, so the code run
inside may interact with other `Thread`s. Runs `co_await fn(args...)` and
returns its result.

Any use of `Thread::call()`, `Thread::post()`, or `ThreadBarrier` requires
this function (rather than `run()`) to be in progress on the main thread.

A specialization of [`ThreadNotification`](#threadnotification) for the
event loop type must be defined.


## `Thread<void>`

```cpp
template<class EventLoopT = void> class Thread;

template<> class Thread<void> {
  public:
    static Thread* current() noexcept;
    bool isCurrent() const noexcept;

    template<class... Args, std::invocable<Args...> Fn>
      requires Awaitable<std::invoke_result_t<Fn, Args...>>
    Awaitable auto call(Fn&&, Args&&...);

    template<class... Args, std::invocable<Args...> Fn>
      requires (!Awaitable<std::invoke_result_t<Fn, Args...>>)
    Awaitable auto call(Fn&&, Args&&...);

    template<class... Args, std::invocable<Args..., CancelToken> Fn>
    Awaitable auto call(Fn&&, Args&&...);

    template<class ErrorPolicy, class... Args, std::invocable<Args...> Fn>
    void post(ThreadBarrier<ErrorPolicy>::Ticket, Fn, Args...) noexcept;

    template<class... Args, std::invocable<Args...> Fn>
    static void enter(Fn&&, Args&&...);

    [[nodiscard]] static auto suspendAll() noexcept;
    [[nodiscard]] static Awaitable auto asyncSuspendAll() noexcept;
};
```

An event-loop-agnostic base class of [`Thread<EventLoopT>`](#thread),
which can exchange messages with other threads, and run asynchronous tasks.

All tasks are thread-affine: a task runs on the thread it was started on,
and only crosses threads through the functions below.

### `call()` {#thread.call}
```cpp
template<class... Args, std::invocable<Args...> Fn>
  requires Awaitable<std::invoke_result_t<Fn, Args...>>
Awaitable auto Thread<void>::call(Fn&& fn, Args&&... args);
```

Runs `co_await fn(args...)` on the target thread and returns its result,
reraising any exceptions.

The caller is suspended until the awaitable completes. Upon cancellation,
the cancellation request is proxised to the child awaitable on the target
thread.

`fn` and `args` are not decay-copied, so they must outlive the `co_await`.
This is naturally the case if the call and the `co_await` are in the same
full expression.

<br/>
```cpp
template<class... Args, std::invocable<Args...> Fn>
  requires (!Awaitable<std::invoke_result_t<Fn, Args...>>)
Awaitable auto Thread<void>::call(Fn&& fn, Args&&... args);
```

Non-asynchronous flavor of `call()`. Runs `fn(args...)` on the target
thread and returns its result.

The caller is likewise suspended until the awaitable completes.
The returned awaitable is non-cancellable.

Similarly to the above, `fn` and `args` are not decay-copied.

<br/>
```cpp
template<class... Args, std::invocable<Args..., CancelToken> Fn>
Awaitable auto Thread<void>::call(Fn&& fn, Args&&... args);
```
Same as above, but allows proxying cancellation request
to the callable.

Runs `fn(args..., cancel-token)` on the target thread. The callable
may query the passed in [`cancel token`](#canceltoken) to check for cancellation.

All three overloads may target the calling thread.

### `post()` {#thread.post}
```cpp
template<class ErrorPolicy, class... Args, std::invocable<Args...> Fn>
void Thread<void>::post(ThreadBarrier<ErrorPolicy>::Ticket ticket,
                        Fn fn, Args... args) noexcept;
```
Arranges for `fn(args...)` to run soon on the target thread and returns
immediately.

`fn` is moved into a heap-allocated message; `args` *are* decay-copied
(unlike `call()`), so any references must be passed explicitly through
`std::ref()`.

`ticket` must be a valid ticket obtained from an open
[`ThreadBarrier`](#threadbarriererrorpolicy); the barrier's scope will not
complete until the message has been processed. If `fn` throws (or returns
a wrapped error per the barrier's [`ErrorPolicy`](../fundamentals/error-handling.md)),
the error is propagated out of the barrier scope.

When posting to the calling thread, `fn` never runs before `post()` returns.
Messages from one thread to another are processed in the order they were
posted.

### `enter()`
```cpp
template<class... Args, std::invocable<Args...> Fn>
static void Thread<void>::enter(Fn&& fn, Args&&... args);
```
Runs `fn(args...)` on the calling thread with an executor set up, so that
`post()`s made from inside it to the calling thread can be deferred cheaply
instead of through `ThreadNotification`.

Meant for wrapping raw event-loop callbacks; code reached through `call()`
or `post()` already runs this way.

### `suspendAll()`, `asyncSuspendAll()`
```cpp
[[nodiscard]] static auto Thread<void>::suspendAll() noexcept;
[[nodiscard]] static Awaitable auto Thread<void>::asyncSuspendAll() noexcept;
```
Parks every other thread at its next message boundary, and returns a guard
which resumes them when destroyed. `suspendAll()` blocks the calling thread
until all other threads have parked; `asyncSuspendAll()` suspends the
calling task instead.

Gives the caller a consistent view of the whole program; intended for
debugging aids such as [`dumpTaskTree()`](lowlevel.md#dumptasktree).
Costly. Nested or concurrent suspensions are not supported.

Once the suspension has completed, parked threads cannot exit until the guard
is destroyed. To avoid a deadlock, do not destroy other `Thread`s, or block
waiting for another thread to do so, while holding the guard. The same applies
to the thread which called `asyncSuspendAll()` until that call completes.


## `Thread<EventLoopT>` {#thread}

```cpp
template<class EventLoopT>
class Thread final : public Thread<void> {
  public:
#if CORRAL_HAS_MULTITHREADING
    explicit Thread(auto&&... eventLoopArgs);
#endif
    ~Thread();

    static Thread* current() noexcept;
    static EventLoopT& currentEventLoop();
};
```

A thread of execution driving its own event loop of the specified type.

### Constructor
```cpp
#if CORRAL_HAS_MULTITHREADING
template<class EventLoopT>
explicit Thread<EventLoopT>::Thread(auto&&... eventLoopArgs);
#endif
```
Constructs an event loop from the given arguments, spawns a new system
thread, and runs the event loop on it.

A specialization of [`ThreadNotification`](#threadnotification) for
`EventLoopT` must be defined.

### Destructor
```cpp
template<class EventLoopT>
Thread<EventLoopT>::~Thread();
```
Stops the event loop and joins the thread.

The thread must be idle: no `call()` targeting it may be in progress, and
no barrier scope holding tickets for it may be open.

### `current()`
```cpp
static Thread<void>* Thread<void>::current() noexcept;
template<class EventLoopT>
static Thread<EventLoopT>* Thread<EventLoopT>::current() noexcept;
```
Returns the `Thread` wrapping the calling system thread, or `nullptr` if
called outside `runThreaded()`.

The `Thread<EventLoopT>` overload also returns `nullptr` if the current
thread drives an event loop of a different type; the `Thread<void>` overload
does not.

### `isCurrent()`
```cpp
bool Thread<void>::isCurrent() const noexcept;
```
Returns true if `this` wraps the calling thread.

### `currentEventLoop()`
```cpp
template<class EventLoopT>
static EventLoopT& Thread<EventLoopT>::currentEventLoop();
```
Returns the event loop of the calling thread. Must only be called when
`Thread<EventLoopT>::current()` is non-null.

Event loops of other threads are deliberately not accessible.


## `ThreadBarrier<ErrorPolicy>`

```cpp
template<class ErrorPolicy = detail::DefaultErrorPolicy>
class ThreadBarrier {
  public:
    class Ticket;

    Awaitable auto scope(Awaitable auto&& aw);
    Ticket get() noexcept;
};

class ThreadBarrier<ErrorPolicy>::Ticket {
  public:
    Ticket() noexcept;                       // degenerate ticket
    Ticket(const Ticket&) noexcept;
    Ticket(Ticket&&) noexcept;
    explicit operator bool() const noexcept; // false iff degenerate
};
```

A scope which keeps track of messages `post()`ed through it, and does not
complete until all of them have been processed on their target threads.
This gives `post()` structured-concurrency semantics: anything a message
refers to may safely be destroyed once the scope completes.

A barrier is not tied to any particular thread; the same barrier may be
used to post messages to multiple threads.

### `scope()`
```cpp
template<class ErrorPolicy>
Awaitable auto ThreadBarrier<ErrorPolicy>::scope(Awaitable auto&& aw);
```
Runs `co_await aw` in context of the open barrier. While the awaitable is
running, `get()` hands out valid tickets.

Once `aw` completes or is cancelled, `scope()` does not complete until the
last outstanding ticket is destroyed.

If any message posted through the barrier failed, the first such error is
propagated out of `scope()` (thrown, or returned per
[`ErrorPolicy`](../fundamentals/error-handling.md)),
and `aw` is cancelled; subsequent errors are lost.

The barrier may be reused by calling `scope()` multiple times in
succession, but not multiple times simultaneously.

### `get()`
```cpp
template<class ErrorPolicy>
ThreadBarrier<ErrorPolicy>::Ticket ThreadBarrier<ErrorPolicy>::get() noexcept;
```
Returns a ticket if the barrier is currently open, or a degenerate ticket
otherwise. Thread-safe.

Tickets may be copied, moved, and held, but the barrier scope cannot
complete while any ticket is alive, so they should be short-lived; storing
one in a long-lived object is a likely deadlock.


## `ThreadPtr<ErrorPolicy>`

```cpp
template<class ErrorPolicy = detail::DefaultErrorPolicy>
class ThreadPtr {
  public:
    ThreadPtr();
    ThreadPtr(Thread<>& thread, ThreadBarrier<ErrorPolicy>::Ticket ticket) noexcept;

    explicit operator bool() const noexcept;
    bool isCurrent() const noexcept;

    Awaitable auto call(auto&& fn, auto&&... args) const;
    void post(auto&& fn, auto&&... args) const& noexcept;
    void post(auto&& fn, auto&&... args) && noexcept;
};
```

A convenience bundle of a `Thread<>*` and a barrier ticket, usable as a
single target for both `call()` and `post()`. Holding a non-degenerate
`ThreadPtr` keeps the corresponding barrier scope from completing.

### Constructors
```cpp
template<class ErrorPolicy>
ThreadPtr<ErrorPolicy>::ThreadPtr();
```
Constructs a degenerate `ThreadPtr`, invalid for `call()`'ing or `post()`'ing things.

<br/>
```cpp
template<class ErrorPolicy>
ThreadPtr<ErrorPolicy>::ThreadPtr(Thread<>& thread,
                                  ThreadBarrier<ErrorPolicy>::Ticket ticket) noexcept;
```
Construct a `ThreadPtr` referring to the given thread and ticket.

### `operator bool()`
```cpp
template<class ErrorPolicy>
explicit ThreadPtr<ErrorPolicy>::operator bool() const noexcept;
```
Returns false iff the pointer is degenerate.

Calling any other function on a degenerate `ThreadPtr` is UB.

### `isCurrent()`
```cpp
template<class ErrorPolicy>
bool ThreadPtr<ErrorPolicy>::isCurrent() const noexcept;
```

Checks whether a (non-degenerate) `ThreadPtr` refers to the calling thread.

### `call()`, `post()`
```cpp
template<class ErrorPolicy>
Awaitable auto ThreadPtr<ErrorPolicy>::call(auto&& fn, auto&&... args) const;
template<class ErrorPolicy>
void ThreadPtr<ErrorPolicy>::post(auto&& fn, auto&&... args) const& noexcept;
template<class ErrorPolicy>
void ThreadPtr<ErrorPolicy>::post(auto&& fn, auto&&... args) && noexcept;
```
Forward to [`Thread::call()`](#thread.call) or [`Thread::post()`](#thread.post)
on the referenced thread, supplying the held ticket to `post()`.
The rvalue overload of `post()` moves the ticket into the message.


## `CancelToken`

```cpp
class CancelToken {
  public:
    explicit operator bool() noexcept;
    bool peek() const noexcept;
    void consume() noexcept;
};
```

Passed as a trailing argument to synchronous functions submitted through
`Thread::call()` or `CpuThreadPool::run()`, allowing them to notice that
the awaiting task has been cancelled.

### `operator bool()`
```cpp
explicit CancelToken::operator bool() noexcept;
```
Returns true if cancellation of the awaiting task has been requested.

Also marks the request confirmed: the function's return value or exception
will then be discarded, and the awaiting task will be cancelled once the
function returns. So, don't check for cancellation until you're prepared
to act on it.

### `peek()`
```cpp
bool CancelToken::peek() const noexcept;
```
Returns the cancellation status without confirming it. If a function never
confirms, the awaiting task resumes normally with its result.

### `consume()`
```cpp
void CancelToken::consume() noexcept;
```
Confirms a pending cancellation request, if any.


## `CpuThreadPool`

```cpp
class CpuThreadPool {
  public:
    using CancelToken = corral::CancelToken;

    template<class EventLoopT>
    CpuThreadPool(EventLoopT& eventLoop, unsigned threadCount);

    template<class F, class... Args>
      requires (std::invocable<F, Args...>
             || std::invocable<F, Args..., CancelToken>)
    Awaitable auto run(F&&, Args&&...);

    bool isDegenerate() const noexcept;
};
```

A tool for offloading CPU-bound work to a pool of worker threads, which
share one submission queue. Unlike `Thread`, work is not targeted at a
particular thread, and the workers do not run event loops of their own.

### Constructor
```cpp
template<class EventLoopT>
CpuThreadPool::CpuThreadPool(EventLoopT& eventLoop, unsigned threadCount);
```
Creates a thread pool with a fixed number of threads, delivering results
to the thread running `eventLoop`.

A specialization of [`ThreadNotification`](#threadnotification) for the
event loop type must be defined.

If a zero thread count is specified, tasks are run inline in the calling
thread, and no worker threads are created.

### `run()`
```cpp
template<class F, class... Args>
Awaitable auto CpuThreadPool::run(F&&, Args&&...);
```
Submits a regular (synchronous) function to the thread pool, to be executed
on one of the worker threads.

Suspends the caller until the function returns, and returns the result of
its execution (reraising any exceptions). Can only be called from the
thread running the event loop the pool was constructed with.

The function may take an optional trailing [`CancelToken`](#canceltoken)
argument, which can be queried periodically for the cancellation status of
the awaitable.

### `isDegenerate()`
```cpp
bool CpuThreadPool::isDegenerate() const noexcept;
```
Returns whether the thread pool was constructed with zero threads, and would
run any submitted tasks inline.


## `DegenerateCpuThreadPool`

```cpp
class DegenerateCpuThreadPool {
  public:
    struct CancelToken;

    DegenerateCpuThreadPool();

    template<class EventLoopT>
    DegenerateCpuThreadPool(EventLoopT&, std::nullptr_t);

    template<class F, class... Args>
      requires (std::invocable<F, Args...>
             || std::invocable<F, Args..., CancelToken>)
    Awaitable auto run(F&&, Args&&...);

    std::true_type isDegenerate() const noexcept;
};
```

A class API-compatible with `CpuThreadPool`, but always running tasks
inline. May be used in contexts where one needs to run a task in a thread
pool on a best-effort basis (or inline if multithreading is not available).


## `ThreadNotification`

```cpp
template<class EventLoopT>
class ThreadNotification {
  public:
    ThreadNotification(EventLoopT&, void (*fn)(void*), void* arg);
    void post(EventLoopT&, void (*fn)(void*), void* arg);
};
```

A traits-like class for waking up the thread running an event loop from
another thread. Used by `CpuThreadPool` to deliver completions, and by
`Thread` to deliver messages.

### Constructor
```cpp
ThreadNotification<EventLoopT>::ThreadNotification(EventLoopT& eventLoop,
                                                   void (*fn)(void*), void* arg);
```
Constructs the notification object.

`eventLoop`, `fn`, and `arg` will match those passed to all `post()` calls.

### `post()`
```cpp
void ThreadNotification<EventLoopT>::post(EventLoopT& eventLoop,
                                          void (*fn)(void*), void* arg);
```
Called from other threads; should arrange for `fn(arg)` to be run soon on
the thread running `eventLoop`.

Multiple calls may or may not be coalesced into a single `fn(arg)` invocation.


## `ThreadSafeHandle`

```cpp
class ThreadSafeHandle {
  public:
    ThreadSafeHandle() = default;
    ThreadSafeHandle& operator=(Handle);
    void resume() && noexcept;
};
```

A thread-affine wrapper around `std::coroutine_handle<>` which can be `resume()`d
from any thread.

### Constructor
```cpp
ThreadSafeHandle::ThreadSafeHandle() = default;
```
Constructs an empty (unbound) handle, not valid for resuming.

### `operator=()`
```cpp
ThreadSafeHandle& operator=(Handle h);
```
Binds the handle to an underlying coroutine handle, allowing `resume()` to be called
on this object once.

This must be called in context of a running `Thread`; i.e. `runThreaded()` must
be in progress.

### `resume()`
```cpp
void ThreadSafeHandle::resume() && noexcept;
```
Arranges `resume()` to be called on the underlying handle in the thread where
binding took place.

The object must remain in scope in between calling its `resume()` and resumption
of the handle in the owning thread. This would normally hold if `ThreadSafeHandle`
is stored as a member variable of a C++ awaiter object.

After the underlying handle is resumed, the object transitions into unbound
(default-constructed) state, and can be re-used.
