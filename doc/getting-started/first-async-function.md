# Your first async function

As a refresher, C++20 introduced support for _coroutines_: functions
whose execution can be suspended and resumed at various points, which
are marked by `co_await` or `co_yield` expressions in the body of the
function.  "Stack frames" for such functions are in fact allocated on
the heap, in order to store the function's parameters and local
variables between each suspension and its corresponding resumption.

Coroutines are a quite general language feature which can be used in
many different ways, some of which have nothing to do with concurrent
programming. This documentation will therefore generally speak of
**async functions** rather than coroutines. An async function is a
coroutine that is defined to return `corral::Task<T>`; `T` represents
the result type of the function. Inside an async function, you can use
a `co_await` expression to invoke another async function (or other
awaitable operation, described later) and wait for it to complete; and
you must use `co_return`, rather than plain old `return`, to specify
the `T` result.

(You can also call normal functions from an async function, using
normal function call syntax without `co_await`. We'll refer to normal
functions as "synchronous functions" when it's important to
distinguish them from async functions.)

Here's our first async function, not that complicated or interesting yet:

```cpp
boost::asio::io_context io_context;
corral::Task<void> async_hello() {
    std::cout << "getting ready..." << std::endl;
    co_await corral::sleepFor(io_context, 100ms);
    std::cout << "Hello, world!" << std::endl;
}
```

Things which can appear to the right of the `co_await` keyword are
called _awaitables_, and each one has an associated result type, which
is the type of the value produced by the `co_await` expression.  (The
result type of `corral::sleepFor()` is void.) Unsurprisingly, the task
handle `Task<T>` returned when you write a call to an async function
is itself awaitable, which allows you to call one async function from
another:

```cpp
corral::Task<void> wrap_hello() {
    std::cout << "Going to greet the world" << std::endl;
    co_await async_hello();
    std::cout << "Greeted the world!" << std::endl;
}
```

OK, great... but how do we actually run these things?

If you look at the documentation for `corral::Task`, you'll see that
pretty much the only thing you can do with it is await it. And you can
only do that from another async function; if you try to write
`co_await` inside a normal, synchronous function, you'll get an
obscure compiler error, perhaps `unable to find the promise type for
this coroutine`. Since your C++ program starts out running a
synchronous function (`main()`), how do we get to the point where we
can run anything async?

The answer is `corral::run()`, an ordinary (synchronous) function
which accepts an event loop (such as the Asio `io_context`) and an
awaitable (most likely the task handle that's returned when you call
an async function without `co_await`), and runs the event loop until
the task represented by the awaitable completes. So to run the
`wrap_hello()` function we defined above, we might write:

```cpp
int main() {
    corral::run(io_context, wrap_hello());
}
```

"Great," you might be saying. "What's the point?"

It's true that this example has not been particularly exciting so far;
we could've done the same thing with plain old `sleep()`. The actual
reason for using async functions is that they let you *do multiple
things at the same time*, with less overhead and less programming
complexity than many other ways of doing multiple things at the same time.
So let's try an example that runs two async functions in parallel:

```cpp
corral::Task<void> hello_twice() {
    std::cout << "Going to greet the world twice" << std::endl;
    co_await corral::allOf(async_hello(), async_hello());
}
int main() {
    corral::run(io_context, hello_twice());
}
```

This outputs:

    Going to greet the world twice
    getting ready...
    getting ready...
          <100ms pause>
    Hello, world!
    Hello, world!

While the first `co_await corral::sleepFor(io_context, 100ms)` was sleeping,
the second one was also able to run. Awaiting something suspends the
*current task* until the awaited operation completes, but other tasks can
still run during that time.

## What's in a task?

We used the word "task", and the type `corral::Task<T>`, several times
in the previous discussion. What do we mean by that, anyway?

A **task** is an independent thread of execution in corral's cooperative
multitasking environment. It might perform some meaningful operation, such
as "retrieve this web page from this server", by composing other tasks:
perhaps "look up the server's IP address", "connect to the server",
"send a request for the web page", and "process the response".
Its operations occur in a well-defined order, with the next not able to
begin until the previous one completes; but *other* (unrelated) tasks'
operations can be arbitrarily interleaved with them.

We say "task" instead of "thread" for consistency with other
frameworks, and because "thread" tends to suggest parallelism and its
associated data-race hazards. Only one corral task is actively
executing (as opposed to suspended at a `co_await` point) at any given
time. Using multiple tasks does not let you use more than 100% of one
CPU core (corral is not a tool for speeding up CPU-bound work) but it
does let your program do "multiple things at once" in the sense of having
multiple places for execution to resume when some action of interest
(receiving on a network socket, etc) completes.

Writing an async function is by far the easiest way to create a task
that does something novel, and the task handle object
`corral::Task<T>` wraps an invocation of specifically an async
function. Async functions are a bit heavyweight, though -- they
generally require a heap allocation for each invocation -- so most of
the primitive operations that corral provides are implemented using
custom awaitable objects rather than async functions. When writing
English, we will generally not insist upon a distinction between these
creatures; for example, we will say that `corral::allOf()` accepts a
series of "awaitables representing child tasks to run" even though some
of them might be implemented using async functions and some not. You
can imagine semantically that corral wraps the non-`Task` awaitables
in short async functions that do nothing but await them; while for
performance reasons this is not what actually occurs, it's a
distinction without a difference for most purposes.


## Where to go next

This section has covered enough to write a simple asynchronous program,
but it has glossed over the ideas that make corral tick.
Before going further, read about them in the fundamentals section:

* [Combiners](../fundamentals/combiners.md) and [nurseries](../fundamentals/nurseries.md)
  are the primary tools for running things concurrently in a structured manner.

* [Structured concurrency](../fundamentals/structured-concurrency.md) explains
  the task tree and the rule that every task must have a parent.

* [Cancellation](../fundamentals/cancellation.md) explains what happens when
  `anyOf()` cancels a loser, and how to clean up after yourself.

The examples above use Asio; see [ASIO support](asio.md) for what corral
provides out of the box. If you are using a different event loop, you will
also need [Integrating an event loop](../guides/event-loop.md) before any of
them will run.
