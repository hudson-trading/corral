# Combiners and wrappers

## `allOf()`

```cpp
Awaitable<std::tuple<R...>> auto allOf(Awaitable<R> auto&&...);
Awaitable<std::vector<R>> auto allOf(AwaitableRange<R> auto&& range);
```
Runs several awaitables concurrently, until all of them complete.

Accepts a series of awaitables which will be run concurrently as
child tasks of `allOf()`. The caller will be suspended until all of
them complete. The result tuple (or vector) contains all the task results
in the order in which they were passed.

If any task throws an exception, the exception will be reraised as
the result of the `allOf()`; any value results or additional exceptions
are lost. Otherwise, if any task terminates by cancellation, the entire
`allOf()` will propagate the cancellation, discarding any results of
tasks that completed normally.


## `anyOf()`

```cpp
Awaitable<std::tuple<std::optional<R>...>> auto anyOf(Awaitable<R> auto&&...);
Awaitable<std::vector<std::optional<R>>> auto anyOf(AwaitableRange<R> auto&& range);
```
Runs several awaitables concurrently, until the first one completes.

Accepts a series of awaitables which will be run concurrently as child tasks
of `anyOf()`. When the first one completes, the remainder will be cancelled.

Returns a tuple (or vector) holding an `optional<R>` for each `Awaitable<R>` argument (`R` is the awaitable's
result type), and the optional is engaged if the corresponding task produced
a result rather than terminating by cancellation.

While typically there won't be more than one non-empty `optional`,
it is possible for multiple awaitables to complete before the cancellation request
takes effect.


## `mostOf()`

```cpp
Awaitable<std::tuple<std::optional<R>...>> auto mostOf(Awaitable<R> auto&&...);
Awaitable<std::vector<std::optional<R>>> auto mostOf(AwaitableRange<R> auto&& range);
```
Like `allOf()`, but tolerates cancellation of some of its children.

Only propagates cancellation if all of its children terminate by
cancellation. Any task that completes normally will have its result
preserved in the `mostOf()` result tuple; the slots corresponding to
tasks that were cancelled will be disengaged.


## `suspendForever`

```cpp
Awaitable<void> auto suspendForever;
```
An awaitable that never completes, but can be cancelled.

Note this is a global constant, not a function; write
`co_await corral::suspendForever;`.

### `CORRAL_SUSPEND_FOREVER()`
```cpp
CORRAL_SUSPEND_FOREVER();
```
A macro equivalent to `co_await suspendForever; std::unreachable()`.

Using this makes sure the compiler knows that execution can't proceed past
`suspendForever`, so it won't hassle you about missing return statements etc.


## `yield`

```cpp
Awaitable<void> auto yield;
```
An awaitable that completes immediately, but introduces
a suspension and cancellation point.

May also be used to force execution of other tasks that are waiting to run.
Note that this does *not* check for I/O, only for immediately runnable tasks.


## `try_()`

```cpp
co_await try_([&]() -> Task<> { /*...*/ })
        .catch_([&](const ExceptionType1& e) -> Task<> { /*...*/ })
        .catch_([&](const ExceptionType2& e) -> Task<> { /*...*/ })
        // more catch_-blocks if needed
        .finally([&]() -> Task<> { /*...*/ });
```
An asynchronous equivalent of a classic try-catch-finally block, which allows
any clause to be asynchronous.

The finally block is guaranteed to execute regardless of whether the try block
exits normally, via an exception, or is cancelled from the outside.
Any local variables in the try block will be destroyed before the finally block
begins execution.

The finally block is shielded from cancellation. If any asynchronous operations
it performs may hang, some extra protection (like a timeout) might be required.

### `CORRAL_TRY`
```cpp
CORRAL_TRY { /*...*/ }
CORRAL_CATCH(const ExceptionType1& e) { /*...*/ }
CORRAL_CATCH(const ExceptionType2& e) { /*...*/ }
CORRAL_FINALLY { /*...*/ };
```
Same as above, but with another, more laconic, syntax.

Note the trailing semicolon, which is required in this case.


## `noncancellable()`

```cpp
Awaitable<T> auto noncancellable(Awaitable<T> auto&&);
```
Wraps an awaitable, shielding it from cancellation (including early
cancellation).


## `disposable()`

```cpp
Awaitable<T> auto disposable(Awaitable<T> auto&&);
```
Wraps an awaitable and marks its value as safe to discard
if the awaitable is cancelled.

This allows a non-cancellable operation, such as one that is implemented
by a library that isn't aware of corral's cancellation extensions, to
nevertheless serve as a cancellation point. It is only likely to be
useful if the wrapped operation completes in a relatively short time
without any side effects.


## `then()`

```cpp
/*Then-Wrapper*/ auto then(auto callable);
Awaitable auto operator | (Awaitable auto, /*Then-Wrapper*/ auto);
```
Allows chaining multiple awaitables into one in a monadic fashion,
without having to allocate a frame on the heap for a glue coroutine.

The resulting value of `then()` can be attached to an awaitable through
`operator|()` (like `sem.lock() | then([](auto& lk) { return sleepFor(io, 3s); })`)
to form an awaitable which would first run the first child awaitable,
and upon its completion call `callable` (passing it the result of the awaitable)
to obtain the second awaitable, then start it and run it to completion.

If the callable accepts the result by reference, its lifetime will be extended
until the second awaitable completes.


## `with()`

```cpp
Awaitable auto with(std::invocable<TaskStarted<T>> auto background,
                    std::invocable<T> auto work);
```
Runs `work` in the context of a running `background`.

First `background` is started; after it signals readiness (by invoking its
`TaskStarted<>` argument), `work` is started concurrently. After `work` completes,
`background` is cancelled, and the result of `work` becomes the result of the whole
`with()` block.

Upon cancellation, `work` is cancelled first; `background` is only cancelled
after `work` completes. If cancelled before `TaskStarted<>` invocation,
`background` gets cancelled right away, and `work` never gets executed.

`background` should never complete normally, unless it returns an error.

### `CORRAL_WITH()`
```cpp
CORRAL_WITH(background, T value) {
    // ...
};
```
Same as above, but with another syntax: the contents of the braces become
the body of the `work` lambda, and the remaining macro arguments (if any)
become its parameter list.

Note the trailing semicolon, which is required in this case.


## `CBPortal<Ts...>`

```cpp
template <class... Ts> class CBPortal {
  public:
    CBPortal();
    CBPortal(CBPortal&&) = delete;
    CBPortal& operator=(CBPortal&&) = delete;

    class Callback {
        Callback();
      public:
        void operator()(Ts... values) const;
    };

    Awaitable</* see below */> auto operator co_await();
};
// The result of awaiting a CBPortal, or an untilCBCalled() that uses the
// portal, depends on the callback signature:
//     co_await CBPortal<>() -> void
//     co_await CBPortal<T>() -> T
//     co_await CBPortal<T1, Ts...>() -> std::tuple<T1, Ts...>
```

A callback portal, which allows a task to wait for a callback to be invoked.
See [Callback portals](../guides/callback-portals.md) for more details,
including important notes about cancellation handling.

### `operator co_await()`
```cpp
Awaitable</* see above */> auto CBPortal<Ts...>::operator co_await();
```
Suspends the caller, waiting for subsequent invocations of the callback.

### `untilCBCalled()`
```cpp
Awaitable</* see above */> auto
untilCBCalled(auto&& initiator, CBPortal<Ts...>& portal);
```
Create a `CBPortal<Ts...>::Callback` and pass a reference to it to the
`initiator` function.

Suspend the caller until the callback is invoked, and return the argument
or arguments that were passed to the callback.
<br/><br/>

```cpp
Awaitable auto untilCBCalled(
    auto&& initiator,
    CBPortal<Ts...>& portal1, CBPortal<Us...>& portal2, ...);
```
Variant that creates multiple callbacks (one for each portal) and passes
all of them to the `initiator` function as separate arguments.

The caller will be suspended until any of the callbacks is invoked. The
result type matches that of `corral::anyOf(portal1, portal2, ...)`.
<br/><br/>

```cpp
Awaitable auto untilCBCalled(auto&& initiator);
Awaitable auto untilCBCalled(auto&& initiator, std::invocable<> auto&& canceller);
```
Simpler variant for cases where at most one callback invocation is
expected.

The callback signature, and thus the result type of the awaitable,
is inferred from the types of arguments accepted by `initiator`. It is
possible to pass an initiator that accepts multiple callbacks in order
to get an effect analogous to the overload of `untilCBCalled()` that accepts
multiple portals.

If a cancellation is received, calls the `canceller` to
prevent the callback from occurring; if no `canceller` is provided then
cancellation will be blocked after the `initiator` has started executing.
