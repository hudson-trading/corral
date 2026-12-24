# Nurseries

## About nurseries

[Combiners](combiners.md) are the most natural tools for work fanout,
but they require the number of child tasks to be known in advance,
and take advantage of this knowledge to economize on heap allocations.

Corral also provides a more dynamic alternative, which is called a **nursery**
(mnemonic: a place for supervising your children).

> _This concept is not specific to corral; it appears (each time under
> a different name) in any framework which adheres (or at least claims to adhere)
> to structured concurrency. The upcoming `std::execution`'s `async_scope`, Python's
> `asyncio.TaskGroup`, and Kotlin's `CoroutineScope` all follow this pattern.
> We took the name "nursery" from
> [Trio](https://trio.readthedocs.io/en/stable/reference-core.html#nurseries-and-spawning),
> which was among the first adopters of this approach
> (and whose high-level design has greatly influenced corral)._

The nursery starts by running a single task, which is specified inline
as the body of an async lambda, and this task can (directly or
indirectly) spawn additional tasks into the nursery by calling the
`start()` method of a `corral::Nursery&` to which it receives a reference.
Due to C++'s lack of support for writing destructors as async functions,
this requires some special syntax that uses a macro:

```cpp
corral::Task<void> foo() {
    CORRAL_WITH_NURSERY(n) {
        n.start(async_hello);
        n.start(wrap_hello);
        co_return corral::join;
    };
}
```

Of course, this example could more easily be written as:

```cpp
corral::Task<void> foo() {
    co_return co_await corral::allOf(async_hello(), wrap_hello());
}
```

But the nursery structure shines when you don't know how many tasks
you're going to run, such as when writing a server's `accept()` loop:

```cpp
corral::Task<void> serve(tcp::socket&);
corral::Task<void> acceptorLoop(tcp::acceptor& acc) {
    CORRAL_WITH_NURSERY(n) {
        while (true) {
            tcp::socket sock = co_await
                acc.async_accept(io_context, corral::asio_awaitable);
            n.start(serve, std::move(sock));
        }
    };
}
```

If the body of the nursery terminates (rather than looping forever),
it must return either `corral::join` or `corral::cancel`. `join` causes
the nursery to wait until all of its other tasks have completed normally,
while `cancel` will make it hurry them along by requesting their cancellation.

`Nursery::start()` accepts a callable which produces an awaitable,
and arguments for it. Both are accepted by value, so any references passed
to `start()` will be copied into a temporary wrapper task, which ensures their
lifetime is extended until completion of the task. This allows async functions
to accept their arguments by reference. Passing arguments by reference
is possible, but has to be requested explicitly by wrapping
the reference into `std::ref` (or `std::cref` for a constant reference):

```cpp
corral::Task<void> foo(int&);
corral::Task<void> bar() {
    int x = 0;
    CORRAL_WITH_NURSERY(n) {
        for (int i = 0; i != 10; ++i) {
            n.start(foo, std::ref(x));
        }
        co_return corral::join;
    };
}
```

Generally only things defined _outside_ the nursery block can safely
be wrapped into `std::ref()` when passing to `Nursery::start()`.

## Suspending `start()`

Sometimes it may be necessary to submit a task into a nursery
and suspend until the task finishes initializing. While it is
possible to express this using existing synchronization primitives:

```cpp
corral::Event started;
CORRAL_WITH_NURSERY(n) {
    n.start([&]() -> corral::Task<> {
        // ...initialize...
        started.trigger();
        // ...work...
    });
    co_await started;
    // ...communicate with the task...
};
```
— the pattern is common enough that there is also a built-in option:
the callable passed to `Nursery::start()` may take a trailing
`corral::TaskStarted` parameter and invoke it after initialization.
When `Nursery::start()` receives such a callable, it returns an
awaitable such that `co_await nursery.start(...)` will both start
the task and wait for its initialization to complete. Using this
feature, the above example looks like:

```cpp
CORRAL_WITH_NURSERY(n) {
    co_await n.start([&](corral::TaskStarted<> started) -> corral::Task<> {
        // ...initialize...
        started();
        // ...work...
    });
    // ...communicate with the task...
};
```

The awaitable will also submit the task if it is destroyed before it is
awaited, so `n.start()` without `co_await` will work as it did without
the `TaskStarted` parameter. If you want to support using the same function
with both `n.start()` and with direct `co_await`, you can let it
accept a final argument of `corral::TaskStarted<> started = {}`, with
a default argument value. The default-constructed `TaskStarted` object
performs no operation when it is called.

When using this feature, the `TaskStarted` object is constructed internally
by the nursery, and will be passed to the function after all user-specified arguments.
This convention makes it difficult to combine use of `TaskStarted`
with default arguments.

A task submitted into a nursery may also communicate a value back
to its spawner, which becomes the result of the `co_await n.start()` expression:

```cpp
CORRAL_WITH_NURSERY(n) {
    int v = co_await n.start([&](corral::TaskStarted<int> started) -> corral::Task<int> {
        started(42);
        // ...further work...
    });
    assert(v == 42);
};
```

If the call to `start()` is cancelled before the child signals its readiness,
cancellation is propagated down to the child, and `start()` waits for the
child to exit (either due to cancellation or otherwise). Invocation of `TaskStarted`
in a cancelled context is a no-op; such a task is *not* reparented to the nursery,
and the value passed to `TaskStarted` (if any) is destroyed. If the value cannot
be discarded safely by calling its destructor, then you should pass it in a different
way, such as an external variable captured by reference in the child:

```cpp
MyObject obj;
CORRAL_WITH_NURSERY(n) {
    co_await n.start([&](corral::TaskStarted<> started) -> corral::Task<> {
        obj = makeObj();
        started();
        // ...work...
    });
    // ...use obj...
};
```

Due to [structured concurrency](structured-concurrency.md) invariants, `obj` in this example
is guaranteed to remain in scope until `started` is invoked in the child task.
