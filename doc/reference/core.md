# Core

## `run()`

```cpp
decltype(auto) run(EventLoop auto& eventLoop, Awaitable auto&& task);
```

Run a task or other awaitable from a non-async context, using the given
event loop `eventLoop`, which must not already be running. Returns the
task's result. This is the entry point into corral for your application.

You must [specialize](../guides/event-loop.md) `EventLoopTraits`
for the `EventLoop` type you are using, in order to teach corral how to interact with it.


## `Awaitable<T>`

```cpp
template <class T, class Ret = Unspecified>
concept Awaitable = ...;
```
If `Awaitable<T>`, then `co_await std::declval<T>()` is well-formed.
If `Awaitable<T, Ret>`, then it additionally has a result type
convertible to `Ret`.

The header `corral/concepts.h` has extensive documentation about corral's
extensions to the awaitable interface to support cancellation and other
features. There are a number of concepts for detecting whether these
extensions have been implemented, but they are not yet exposed publicly.


## `Handle`

```cpp
using Handle = std::coroutine_handle<void>;
```
A typedef for `std::coroutine_handle<void>`, which shows up as a parameter
of `await_suspend()` and `await_cancel()`, among other places.


## `Task<T>`

```cpp
template <class T = void>
class [[nodiscard]] Task {
  public:
    using promise_type = ...;

    Task();
    ~Task();
    Task(Task&&) noexcept;
    Task& operator=(Task&&) noexcept;

    explicit operator bool() const;
    Awaitable<T> auto operator co_await();
};
```

A "task handle" that manages an invocation of an async function. This type
shows up primarily as the type returned by an async function whose
result is `T`. `Task<>` is an alias for `Task<void>`.

### `operator bool()`
```cpp
Task<T>::operator bool() const;
```

Test whether this task handle is associated with any task.
A default-constructed or moved-from `Task` is not associated with
any task.

### `operator co_await()`
```cpp
Awaitable<T> auto Task<T>::operator co_await();
```
Awaiting on the `Task` starts executing the async function that it's
wrapping, and suspends the caller until the function completes.

## `just()`
```cpp
template<class T> Awaitable<T> auto just(T);
Awaitable<void> auto noop();

template<std::floating_point T> Awaitable<T> auto justApx(T);
```

Constructs an immediately-ready awaiter, yielding a value of type `T`
(for `just()`) or void (for `noop()`). These awaiters are immediately
convertible to `Task<T>` (or `Task<void>`, respectively), and such conversion
bypasses any heap allocations (provided `T` is small enough to fit into
one machine word, and has a few spare bits in its binary representation
to tell a value from a coroutine).

`justApx()` behaves like `just()`, but zeroes out the two least-significant
bits of the mantissa to avoid heap allocation.


## `Nursery`

```cpp
class Nursery {
  private:
    Nursery();
    Nursery(Nursery&&);
  public:
    template<class Callable, class... Args>
      requires(Awaitable<std::invoke_result_t<Callable, Args...>>)
    void start(Callable, Args...);

    template<class Ret = Unspecified, class Callable, class... Args>
      requires(Awaitable<std::invoke_result_t<Callable, Args..., TaskStarted<Ret>>)
    Awaitable<Ret> auto start(Callable, Args...);

    void cancel();

    size_t taskCount() const noexcept;
    Executor* executor() const noexcept;
};

Task<void> openNursery(Nursery*&, TaskStarted<> = {});
```

A scope in which a dynamic number of child tasks can run.

### `CORRAL_WITH_NURSERY()`

```cpp
CORRAL_WITH_NURSERY(nursery) {
    // ...
    co_return corral::join; // or corral::cancel
};
```

Create a nursery that is bound to the current scope. This must be
written within an async function.

The contents of the braces become the body of an async lambda that runs
as the first task in the nursery. It can start other tasks using
its `nursery` parameter, which has type `Nursery&`.

You are free to choose a different name than `nursery` if
you like. The block must finish with one of `co_return corral::join;` or
`co_return corral::cancel;`. If you return `join`, the nursery will wait
patiently for all tasks that were started in it to exit; `cancel` will
cancel them instead (but still wait for them to exit in response).


### `start()`
```cpp
template<class Callable, class... Args>
    requires(Awaitable<std::invoke_result_t<Callable, Args...>>)
void Nursery::start(Callable, Args...);
```
Start `std::invoke(callable, args...)` (which must yield an awaitable)
in the nursery. The awaitable will not actually start executing until the next
`co_await` point is reached.

The callable and its arguments will be moved into storage that remains valid
until the task completes.

All arguments are taken by value. `std::ref()` and `std::cref()` may be used
to pass arguments by reference, if the caller takes responsibility
for the referents' lifetimes; generally only objects
defined outside the nursery block can safely be passed by reference.
<br/><br/>

```cpp
template<class Ret = Unspecified, class Callable, class... Args>
    requires(Awaitable<std::invoke_result_t<Callable, Args..., TaskStarted<Ret>>)
Awaitable<Ret> auto Nursery::start(Callable, Args...);
```
Start `std::invoke(callable, args..., TaskStarted{...})` in the nursery,
and suspend the caller until the task invokes its `TaskStarted` argument.

Until its invocation the task is considered to be a child task
of the spawner: any exceptions raised by the child get reraised as
the result of `start()`, and cancellation of the spawner is proxied
to the child task.

Upon the invocation of the `TaskStarted` object
the task is reparented to the nursery, unless the task is being cancelled.

If the task accepts a `TaskStarted<T>` for a non-void type T, its
invocation requires a value of that type, which will become the result
of the `co_await start(...)` expression in the spawner. If this
result type can't be deduced automatically, which might happen when
calling a generic lambda for example, you can specify it as a template
argument to `start()`.


### `cancel()`
```cpp
void Nursery::cancel();
```
Request cancellation of all tasks in the nursery, including those that
have not started yet. (A task started after `cancel()` will still start,
but is likely to terminate by cancellation the first time it tries to
await something.)


### `taskCount()`
```cpp
size_t Nursery::taskCount() const noexcept;
```
Returns the number of tasks currently running in the nursery.

### `executor()`
```cpp
Executor* Nursery::executor() const noexcept;
```
Returns a pointer to the [executor](lowlevel.md#executor) this nursery is using.
This is typically inherited from the nursery's parent task. After the nursery
is closed (all tasks have exited and no more will be accepted),
the executor will be null.

### `openNursery()`
```cpp
Task<void> openNursery(Nursery*& ptr, TaskStarted<> started = {});
```
Opens a new nursery, and sets `ptr` to point to it.
The nursery remains open until the task is cancelled, and `ptr` will be
reset to null after all tasks in the nursery complete or cancel and
the nursery closes.


## `UnsafeNursery`

```cpp
class UnsafeNursery: public Nursery {
public:
    explicit UnsafeNursery(EventLoop auto& eventLoop);
    ~UnsafeNursery();

    void close();
    void asyncClose(std::invocable<> auto continuation);
};
```

A variant of a `Nursery` for certain use cases (typically
[bridging](../guides/unsafe-nurseries.md) to callback-based code) when one
cannot arrange to have all work be performed in a tree of async tasks
rooted at `corral::run()`.

### Constructor
```cpp
UnsafeNursery::UnsafeNursery(EventLoop auto& eventLoop);
```
Unlike a regular nursery, an `UnsafeNursery` can be constructed anywhere,
for example as a member variable of a class. Like `corral::run()`, it needs a reference
to the event loop that's being used to drive the tasks in the nursery.

### `close()`
```cpp
void UnsafeNursery::close();
```
Cancels any tasks still running in the nursery. If any task cannot
be synchronously cancelled, triggers an assert.

After `close()` returns, submitting any further tasks to the nursery
is disallowed (doing so would trigger an assert).

### Destructor
```cpp
UnsafeNursery::~UnsafeNursery();
```
Calls `close()` before destroying the nursery.

### `join()`
```cpp
Awaitable auto UnsafeNursery::join();
```
Adopts the unsafe nursery as a regular one.

The caller becomes the new parent of the nursery; any exceptions raised
from any tasks in the nursery will be re-raised from `join()`, and cancelling
`join()` cancels all tasks in the nursery.

`join()` does not complete until all tasks in the nursery do.


### `asyncClose()`
```cpp
void UnsafeNursery::asyncClose(std::invocable<> auto continuation);
```
Cancels all tasks in the nursery. Once there are no tasks remaining,
closes the nursery (so no new tasks can be started) and invokes the given
continuation callback.

The continuation callback may safely destroy the
nursery.


## `EventLoopTraits`

```cpp
class EventLoopID {
  public:
    explicit constexpr EventLoopID(const void*);
};

template <class T, class SFINAE = void>
struct EventLoopTraits {
    static void run(T&);
    static void stop(T&);
    static bool isRunning(T&) noexcept;
    static EventLoopID eventLoopID(T&);
};
```

A traits type that you can specialize for your event loop `T`
in order to teach corral how to interact with it.

### `run()`
```cpp
static void EventLoopTraits<T>::run(T&);
```
Runs the event loop. Should not return until `stop()` is called.

### `stop()`
```cpp
static void EventLoopTraits<T>::stop(T&);
```
Requests the event loop to stop; `run()` should return soon.

### `isRunning()`
```cpp
static bool EventLoopTraits<T>::isRunning(T&) noexcept;
```
Returns `true` if the event loop is currently running.

Only used to guard against re-entering the same event loop;
if infeasible to implement, it's OK to always return `false`.


### `eventLoopID()`
```cpp
static EventLoopID EventLoopTraits<T>::eventLoopID(T& eventLoop);
```
Returns a unique identifier for the event loop that `eventLoop` wraps.

For the vast majority of use cases, `return EventLoopID(&eventLoop)` will suffice.
However, if one event loop is running on top of another (through any
sort of "guest mode"), or if the same event loop might be accessed
through multiple objects, this should be implemented to look inside
that abstraction and return the ID of the topmost/"host" event loop.
