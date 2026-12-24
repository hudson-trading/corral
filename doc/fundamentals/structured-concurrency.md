# Structured concurrency

## No detached execution

The [Getting started](../getting-started/first-async-function.md) page said nothing about spawning tasks
that outlive their parent task, or that don't have a parent task ("detached"),
both of which are common operations in other concurrency frameworks.
In fact, corral does not provide such functionality!

Detached execution — i.e. when an asynchronous function is arranged to run
in the background, alongside the rest of the program, and simply disappear without
a trace upon completion — is, by far, the biggest source of problems in asynchronous code,
all stemming from a fundamental limitation: _it is impossible from outside
to tell whether a background operation completed_. This opens up all sorts
of questions about the lifetime of any objects used by the background operation.

Consider this snippet (assuming there were a `co_spawn()` primitive):

```cpp
std::array<char, 1024> buf = /*...*/;
tcp::socket s = /*...*/;

co_spawn([&]() -> corral::Task<> {
    co_await asio::async_write(s, asio::buffer(buf), corral::asio_awaitable);
});
// When to destroy `buf` and `s`?
```

Here the coroutine might take a considerably long time to complete, during which
both `s` and `buf` must remain alive.

In practice, working around this would mean lots of `shared_ptr`s floating around,
which contaminate object ownership and hinder overall reasoning about code.

Another related problem is error handling and propagation. If the background
coroutine hits an error (say, raises an exception), it has no place to re-raise
the exception from. Unless all background functions are wrapped in try/catch
blocks, we essentially have to choose between dropping errors on the floor
and hard-crashing the whole program through `std::terminate()`.


## RAII won't help

Since we're writing in C++, it may feel natural to employ RAII to model the lifetime
of a background operation: say, have this `co_spawn()` return a handle
for the coroutine running in the background. So for the above example, if we
put `auto bg = co_spawn(...)`, then it would get destroyed before `s` and `buf`,
thus ensuring object lifetime.

This, however, would not help much in practice:

First, we would need to handle the situation where the destructor
of an unfinished coroutine runs; however, we cannot do much of anything here:
regardless of whether we decide to wait for coroutine completion or cancel
it prematurely, either might need some time to complete (remember that
cancellation may be [asynchronous](cancellation.md)),
and destructors cannot be asynchronous and need to complete immediately.

Reraising errors from a handle's destructor is also problematic, since
destructors are not meant to ever fail. Whichever error reporting policy
(error values, `std::expected<>`, C++ exceptions) is used in a codebase,
a destructor cannot use it (destructors don't return values, and are typically
marked `noexcept`).

A more fundamental problem is that a destructor may not even be reachable,
which happens typically in coroutines handling a potentially never-ending
flow of I/O events. Consider this archetypal TCP acceptor loop:

```cpp
auto bg = co_spawn(some_background_bookkeeping);
tcp::acceptor listener(io_context, tcp::endpoint(tcp::v4(), port));
while (true) {
    tcp::socket s = co_await listener.async_accept(io_context,
                                                   corral::asio_awaitable);
    co_await serve(std::move(s));
}
// implicit bg.~Task() call
```

(Disregard the fact that it cannot handle two incoming connections concurrently.)

Here, even if we somehow managed to propagate an error out of the task
destructor (say, marked it `noexcept(false)`), this would not help us much,
since this destructor follows an infinite loop — so any error reported
by the background task is essentially dropped on the floor.


## The task tree

To solve all these problems systematically, we need to give up on the very
idea of unsupervised background execution. Instead, corral adheres
to the following rule:

> ***A task can only run when it's being awaited by another task.***

Of course, using [combiners](combiners.md) and [nurseries](nurseries.md), a task
can await multiple other tasks simultaneously, and in fact this is the
primary mechanism for creating concurrency in corral applications. But
each task needs a parent somewhere, and the parent has to be waiting
(rather than doing other work), so that it is ready to promptly act on
any exceptional result of its children.

This structure where each task has one parent and each parent can have
multiple children logically produces a tree, which we call the "task
tree". The tree structure gives us several useful properties:

* Any unhandled exception in a child task can be reraised in its parent;
  if this process continues all the way up the tree, it will be raised
  out of `corral::run()`.

* If a task is [cancelled](cancellation.md), the cancellation affects everything
  underneath it in the task tree; the cancellation request propagates
  down the tree, and corresponding outcomes of "I was cancelled rather
  than producing a value" propagate back up.

* Exceptions and cancellation can interact: if one child of a nursery/combiner
  throws an exception, the parent will cancel its other children in order to
  propagate the exception as quickly as possible. (Remember that the parent
  can't complete, including with an exception, while any of its children
  are still running; the parent must remain running to supervise the children
  for as long as any of the children are still alive.)

* C++ scopes and destructors work as expected:
  ```cpp
  corral::Task<void> foo() {
      std::ifstream ifs("/etc/passwd");
      co_await publishOnFacebook(ifs);

      // publishOnFacebook() is guaranteed to be done with ifs,
      // so it can be safely closed here
  }
  ```
  In this example, there is no way for `publishOnFacebook()`
  to continue running after it has returned (through spawning a detached
  task or something), so the caller can rely on the `ifs` destructor
  doing its job. Likewise, if the `foo()` task is being cancelled,
  it will first cancel the child `publishOnFacebook()`, and then
  destroy `ifs`.

There is a fantastic article by Nathaniel J. Smith,
["Notes on structured concurrency, or: Go statement considered harmful"](https://tinyurl.com/mvuecu3k),
which goes into more detail on the idea of structured concurrency;
corral users are _highly recommended_ to read it in order to
familiarize themselves thoroughly with the concept and its implications.

Sometimes it is essential to be able to spawn a task which would outlive
its spawner. Corral provides a controlled way to do so;
see [Live objects](live-objects.md) for details. For code that has no
async parent at all, such as a callback invoked by a legacy event loop,
there is also a deliberate escape hatch in the form of
[unsafe nurseries](../guides/unsafe-nurseries.md).
