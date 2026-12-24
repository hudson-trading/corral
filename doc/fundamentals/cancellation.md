# Cancellation

## About cancellation

A task can be cancelled, most likely by the `anyOf()` combiner
when its sibling completes.

A cancellation request propagates recursively *down* the task tree:
when a task is to be cancelled, the cancellation request is forwarded
to whatever thing(s) it's awaiting (which might well be another task).
If it's not awaiting anything at the moment — if it's actively
running, or scheduled on the executor to run imminently — then the
cancellation request will be held until it awaits something and then
forwarded to that thing.

The actual cancellation, in the sense of interrupting an operation in
progress, is implemented by the primitive awaitables at the leaves of
the task tree. Each awaitable receives a cancellation request and
decides whether and when to confirm/"take" the cancellation (i.e.,
promise that the operation it represents is not going to complete
normally). Depending on the awaitable's implementation and the
constraints imposed by the operation it's modeling, it may take
cancellation immediately (synchronously) when requested, or after
a delay to perform some cleanup (asynchronously), or might not
support cancellation at all.

Most primitive operations are synchronously cancellable before they
start running, even if their awaitables were not written to support
cancellation; this is relevant if their parent task has a pending
cancellation, for example. Cancellation of an operation after it has
already started requires more cooperation from the awaitable (it might
need to coordinate with external entities, such as an operating system
to which it's submitted I/O requests) and is thus more likely to work
only asynchronously, or not at all.

When a primitive operation or other task is successfully cancelled,
the cancellation result propagates *up* the task tree. Its parent
effectively sees a third type of task outcome, besides the familiar "completed
by returning a value" and "completed by throwing an exception":
the new "completed by propagating cancellation". (We say "propagating"
cancellation because the cancellation request originally came from
outside the task that is completing with this status.)

* If the parent is an async function, it will respond to the
  cancellation of its child by destroying its local variables and
  parameters, and then propagating cancellation to its own parent.
  You can use a RAII guard such as `folly::ScopeGuard` to perform
  synchronous cleanup operations when a cancellation occurs. You _cannot_
  use a `catch` clause, not even `catch (...)`, because cancellation
  is not an exception.

* If the parent is a combiner, its behavior depends on the specific
  combiner. For example, `corral::anyOf()` will produce a result if
  _any_ of its child tasks produce a result, propagating cancellation
  only if all child tasks are cancelled. `corral::allOf()` is the
  reverse: it will produce a result only if _all_ of its child tasks
  produce results, which means it propagates cancellation if any of
  its child tasks were cancelled. (Both will propagate any exception
  raised by a child, even if other tasks were cancelled, because the
  exception preempts the question of how to construct the result value.)

By leveraging the task tree in this way, corral's cancellation system
makes it easy to cancel deeply nested task structures.  For example,
cancelling the `acceptorLoop()` task shown in [Nurseries](nurseries.md) will also cancel any
`serve()` tasks that it spawned.


## Asynchronous resource cleanup

In certain cases, resource cleanup needs to be asynchronous as well,
making it infeasible to use RAII. For such cases, corral provides an
equivalent of a try/finally block which allows both clauses to be
asynchronous:

```cpp
struct AsyncFD {
    static corral::Awaitable<AsyncFD> auto open(std::string);
    corral::Awaitable<void> auto close();
};

corral::Task<void> workWithAsyncFD() {
    AsyncFD fd = co_await AsyncFD::open("...");
    co_await corral::try_([&]() -> corral::Task<void> {
        // do something with fd
    }).finally([&]() -> corral::Task<void> {
        co_await fd.close();
    });
}
```

This way, regardless of whether the innermost task completes, exits
via exception, or is cancelled from the outside, `fd` will be closed
asynchronously, and the outer task will not get resumed until the close
completes.

Another syntax for the above is available, which creatively (ab)uses
C++ macros:

```cpp
corral::Task<void> workWithAsyncFD() {
    AsyncFD fd = co_await AsyncFD::open("...");
    CORRAL_TRY {
        // do something with fd
    }
    CORRAL_FINALLY {
        co_await fd.close();
    }; // <- the trailing semicolon is required here
}
```

Because merely entering or returning from an async function is not a
cancellation point _in itself_, the above code snippet can be
rewritten with more tasks without any changes to semantics
and without adding any additional cancellation points:

```cpp
corral::Task<AsyncFD> openAsyncFD() {
    co_return co_await AsyncFD::open("...");
}
corral::Task<void> consumeAsyncFD(AsyncFD fd) {
    CORRAL_TRY { /* ... */ }
    CORRAL_FINALLY { co_await fd.close(); };
}

corral::Task<void> workWithAsyncFD() {
    AsyncFD fd = co_await openAsyncFD();
    co_await consumeAsyncFD(std::move(fd));
}
```

If the try/finally block is cancelled from the outside, the finally clause
will not itself see the cancellation. If it's doing something that
might block indefinitely, it should impose an internal timeout to avoid
deadlocking the program.



## Controlling cancellation

A few wrappers let a task adjust how cancellation applies to a
particular awaitable; see the [reference](../reference/combiners.md)
for exact signatures.

* `noncancellable(aw)` shields `aw` from cancellation entirely (including
  early cancellation). The surrounding task will still be cancelled once
  `aw` completes.

* `disposable(aw)` marks the result of `aw` as safe to discard, so that an
  operation which does not support cancellation itself can nevertheless
  serve as a cancellation point: a pending cancellation is taken as soon
  as `aw` completes, and its result is thrown away.

* `yield` completes immediately, but introduces a suspension and
  cancellation point. Long-running loops with no other `co_await`s in
  them should `co_await corral::yield` periodically to remain
  cancellable (and to let other tasks run).

Functions executing on a thread pool cannot be cancelled by any of the
above; see [Multithreading](../guides/multithreading.md) for the
`CancelToken` mechanism that covers that case.
