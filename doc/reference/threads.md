# Multithreading support

## `ThreadPool`

```cpp
class ThreadPool {
  public:
    class CancelToken;

    template<class EventLoopT>
    ThreadPool(EventLoopT& eventLoop, unsigned threadCount);

    template<class F, class... Args>
      requires (std::invocable<F, Args...>
             || std::invocable<F, Args..., CancelToken>)
    Awaitable auto run(F&&, Args&&...);

    bool isDegenerate() const noexcept;
};

class ThreadPool::CancelToken {
  public:
    explicit operator bool() noexcept;

    bool peek() const noexcept;
    void consume() noexcept;
};
```

A tool for offloading CPU-bound work, allowing it to run concurrently with the main
(event-dispatching) thread.

### Constructor
```cpp
template<class EventLoopT>
ThreadPool::ThreadPool(EventLoopT& eventLoop, unsigned threadCount);
```
Creates a thread pool featuring a fixed number of threads and delivering results
to the thread running `eventLoop`.

A specialization of [`ThreadNotification`](#threadnotification) for the
event loop type must be defined.

If a zero thread count is specified, tasks are run inline in the calling thread,
and no worker threads are created.

### `run()`
```cpp
template<class F, class... Args>
Awaitable auto ThreadPool::run(F&&, Args&&...);
```
Submits a regular (synchronous) function to the thread pool, to be executed
on one of the worker threads.

Suspends the caller until the function returns, and returns the result of
its execution (reraising any exceptions). Can only be called from the main
thread.

The function may take an optional `ThreadPool::CancelToken` argument, which
can be queried periodically for the cancellation status of the awaitable
(see below).

### `isDegenerate()`
```cpp
bool ThreadPool::isDegenerate() const noexcept;
```
Returns whether the thread pool was constructed with zero threads, and would
run any submitted tasks inline.

### `CancelToken::operator bool()`
```cpp
explicit ThreadPool::CancelToken::operator bool() noexcept;
```
Returns true if cancellation of the coroutine suspended on `ThreadPool::run()`
has been requested.

Also marks the cancellation request confirmed, so if it returned true, any
return value or generated exception will be discarded. The coroutine will
remain suspended until the function returns.

### `CancelToken::peek()`
```cpp
bool ThreadPool::CancelToken::peek() const noexcept;
```
Queries the cancellation status (like `operator bool()`),
but does not confirm the cancellation.

### `CancelToken::consume()`
```cpp
void ThreadPool::CancelToken::consume() noexcept;
```
Marks the cancellation as taken.


## `DegenerateThreadPool`

```cpp
class DegenerateThreadPool {
  public:
    class CancelToken;

    DegenerateThreadPool();

    template<class EventLoopT>
    DegenerateThreadPool(EventLoopT&, std::nullptr_t);

    template<class F, class... Args>
      requires (std::invocable<F, Args...>
             || std::invocable<F, Args..., CancelToken>)
    Awaitable auto run(F&&, Args&&...);

    std::true_type isDegenerate() const noexcept;
};
```

A class API-compatible with `ThreadPool`, but always running tasks inline.
May be used in contexts where one needs to run a task in a thread pool on a
best-effort basis (or inline if multithreading is not available).


## `ThreadNotification`

```cpp
template<class EventLoopT>
class ThreadNotification {
  public:
    ThreadNotification(EventLoopT&, void (*fn)(void*), void* arg);
    void post(EventLoopT&, void (*fn)(void*), void* arg);
};
```

A traits-like class for delivering completion events from worker threads
to the main thread.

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
Called from worker threads of a thread pool; should arrange for `fn(arg)`
to be run soon on the main thread.

Multiple calls may or may not be coalesced into a single `fn(arg)` invocation.
