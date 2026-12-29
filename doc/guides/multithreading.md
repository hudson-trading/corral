# Multithreading

A typical concurrency framework might allow running the same event loop,
and handling events, concurrently from multiple threads. While this may (or
may not) increase overall performance, it comes at the cost of all the
problems typical of multithreaded code, including possible data races and
lots of synchronization.

Historically corral had no multithreading support, and we have benefited
greatly from the easier reasoning this allows: a piece of code runs
uninterrupted between `co_await`s, and no synchronization primitives (such
as mutexes) are needed. Therefore, before reaching for threads, you may want
to make sure one event loop is actually the bottleneck; this is unlikely
unless you have CPU-intensive tasks or handle a considerable amount of I/O
(like tens of thousands of TCP connections).

When dealing with multithreading, corral still adheres to structured
concurrency, so all tasks, regardless of the threads they run on, still form
a tree rooted at `corral::run()` (to be more precise, `runThreaded()`; see
below), with errors propagating up the tree and cancellation propagating
down the tree as appropriate; errors are never dropped on the floor.

Each running thread has one exclusively owned event loop (like
`asio::io_context` or a Qt event loop), so any leaf asynchronous operation
initiated on a particular thread is guaranteed to complete on the same
thread. Combined with the lack of any option to reschedule a coroutine on a
different thread, this makes all tasks _thread-affine_: each task can only
run on a specific thread, and any thread boundaries in the task tree need to
be explicit. This overall keeps reasoning about code (reasonably) simple:
one can typically partition the internals of a class into sections only
touched by specific threads, and much synchronization remains unnecessary.

!!! note
    None of the multithreading functionality described below is meant for
    doing blocking I/O through libraries, services, or protocols lacking an
    asynchronous API. *Light* use of threads for blocking I/O might work, but
    if you simultaneously submit more blocking calls (non-asynchronous
    `Thread::call()` or `CpuThreadPool::run()`) than the number of threads
    you've started, you run the risk of a deadlock if every active thread is
    waiting for an event that will be performed by a task that hasn't yet
    been scheduled. Even without a deadlock, scalability will be poor
    compared to an async-native implementation.

The preferred way of interacting between threads is _sending messages_,
i.e. shipping a piece of work (a callable and its arguments) to execute on
the target thread.

This guide walks through the facilities involved; see the
[API reference](../reference/threads.md) for the exact signatures.


## Entering the thread universe

`Thread<EventLoop>` represents an execution thread, equipped with its own
event loop (available through `Thread::currentEventLoop()`). Thread objects
are constructible (except in single-threaded environments; see
[below](#single-threaded-environments)), and start their underlying thread
immediately. `~Thread()` shuts down the underlying thread and joins it; this
requires the thread to be idle, which naturally holds if the thread is not
destroyed in the middle of a `call()` or a barrier scope (see below).

Interaction only happens between `Thread` objects, so the initial system
thread also needs to be wrapped in a `Thread`. This is done through the
`corral::runThreaded()` entry point, which sets up a `Thread` around the
calling system thread and the passed-in event loop, but otherwise behaves
like `corral::run()`.

In the threaded environment, the current thread is accessible through
`Thread::current()`, and the event loop object associated with the current
thread is available through `Thread::currentEventLoop()`. Event loops
associated with other threads are not normally available, for safety
reasons: event loops are not necessarily thread-safe, and each event loop is
likely in use by the thread which wraps it.


## Offloading asynchronous work

Once a thread is constructed, its `call()` method can be used to invoke a
callable (regular or asynchronous) on the target thread. This method is
asynchronous and suspends the calling task until the callable completes
(and, if it yielded an awaitable, until the awaitable completes), and
returns the result of its execution:

```cpp
using AsioThread = corral::Thread<asio::io_context>;
AsioThread thread;

std::string data = co_await thread.call([]() -> corral::Task<std::string> {
    tcp::socket s(AsioThread::currentEventLoop());
    co_await asio::async_connect(s, ...);
    std::array<char, 1024> buf;
    auto len = co_await s.async_read_some(asio::buffer(buf),
                                          corral::asio_awaitable);
    co_return std::string(&buf[0], len);
});
```

!!! note
    As mentioned above, each thread has its own event loop (in this
    example, an `asio::io_context`), and any relevant objects (like
    `tcp::socket`) should be constructed around the right `io_context`,
    which in practice means creating them in the target thread. Creating a
    socket in one thread and then awaiting its `async_read_some()` from
    another thread will likely hang.

    To ship asynchronous objects (like sockets) across threads, it may be
    necessary to `release()` the native handle in one thread, and construct
    a new socket around it in another thread.

For asynchronous operations, cancellation works as usual. If the parent task
which made the `call()` is cancelled in the calling thread, the request is
shipped to the target thread, cancellation of the child task is requested
there, and the parent is only resumed once cancellation of the child is
fully processed. This allows offloading asynchronous tasks which never
complete on their own.

For example, a TCP acceptor loop of an archetypal TCP server might look like
this:

```cpp
std::array<AsioThread, 16> threads;
size_t thrIdx = 0;

co_await threads[0].call([&]() -> corral::Task<void> {
    tcp::acceptor acceptor(AsioThread::currentEventLoop(), tcp::endpoint(...));
    CORRAL_WITH_NURSERY(n) {
        while (true) {
            tcp::socket sock =
                    co_await acceptor.async_accept(corral::asio_awaitable);
            thrIdx = (thrIdx + 1) % threads.size();
            n.start([&, th = thrIdx, nh = sock.release()]() -> corral::Task<> {
                co_await threads[th].call([&]() -> corral::Task<> {
                    tcp::socket s(AsioThread::currentEventLoop(), tcp::v4(), nh);
                    co_await serve(s);
                });
            });
        }
    };
});
```

Here the fact that accepting incoming TCP connections and serving them
happens in a thread pool becomes an implementation detail, which callers
need not worry about; cancelling the whole thing correctly shuts down any
in-progress asynchronous tasks, and the threads themselves are joined once
they go out of scope.

When the callable completes on the target thread, it is destroyed on that
thread (in practice, this means any scope guards inside a passed lambda also
run on the target thread), and only then does the caller resume (on its own
thread).

(Transitive) self-calling is allowed: `Thread::call()` may target the
calling thread, or it may run something on another thread which in turn
`Thread::call()`s the original thread. Since suspending a coroutine on
`Thread::call()` yields to the event loop rather than blocking the thread,
this does not result in a deadlock.


### Non-asynchronous functions

As noted above, `Thread::call()` can also take a regular (non-asynchronous)
function. In this case the function is invoked in the target thread, and
the result of its invocation is returned to the calling thread.

Such invocations are not cancellable by default, since it's not possible to
interrupt a regular function executing on another thread in the middle of
its execution. This might cause long-running functions submitted through
`Thread::call()` to undesirably delay cancellation of the async tasks
awaiting them. To mitigate this, such a function may take a final argument
of type `corral::CancelToken`, and query it periodically to check whether it
has been requested to wrap up early:

```cpp
SHA256 hash = co_await thread.call(
    [&](corral::CancelToken cancelled) {
        SHA256_CTX ctx;
        const char* begin = data.data();
        size_t size = hdr.DataSize;

        SHA256_Init(&ctx);
        while (size != 0 && !cancelled) {
            size_t chunkSize = std::min(size, size_t{4096});
            SHA256_Update(&ctx, begin, chunkSize);
            begin += chunkSize, size -= chunkSize;
        }

        SHA256 out;
        SHA256_Final(&ctx, out.data);
        return out;
    });
```

In this example, when the calling coroutine gets cancelled, the hasher will
finish the 4 KB chunk it is currently processing, and then exit early.

If a function queries its `CancelToken` and it returns true, the
cancellation is considered taken and confirmed. When such a function returns
(normally or through an exception), its result is discarded, and
cancellation continues normally. `CancelToken` also provides a `peek()`
function, which can be used to query for cancellation without confirming
it. If the cancellation was never confirmed, the caller resumes normally and
receives the result of the child invocation.


### Unidirectional message posting

Sometimes it might be necessary (most likely, for performance reasons) to
schedule a function to run on another thread, and then continue without
waiting for its completion. For example, one thread may receive messages
and then pass them to another thread for processing.

This can be done through a regular `Thread::call()` submitted to a
background nursery, but this has extra performance overhead (because the
result of the `call()` needs to be shipped back to the calling thread, only
to be immediately discarded there, and thread hops may not be cheap). To
accommodate such use cases, there is another function,
`Thread::post(ticket, fn, args...)`, which likewise takes a callable and
arranges for it to be called soon on the target thread, but (unlike
`call()`) returns immediately.

This looks a lot like detached execution, and naturally raises questions
about error propagation and the lifetime of the things involved. Consider
this snippet:

```cpp
MyObj* obj = ...;
thread->post(..., [=]{ obj->handle(thing); });
// ...a little later...
delete obj;
```

Here the `obj->handle()` call and the object destruction are unsequenced,
and the object may get destroyed prematurely, while `handle()` is still en
route to the target thread.

To address that, there is another synchronization primitive,
`ThreadBarrier`, which typically denotes a scope where a target object may
be in use and should be kept alive. `Thread::post()` requires a valid
ticket, which may be obtained through `ThreadBarrier::get()`, which in turn
requires the barrier's `scope()` to be running.

When the scope body completes (or gets cancelled), the scope itself does
not complete until all in-flight `post()`ed messages are delivered and
processed in their target threads. Therefore, if all `post()` calls
targeting an object only happen within the barrier scope, then the object
can be safely reclaimed after the scope completes.

```cpp
class MyServer {
    corral::ThreadBarrier<> barrier;
    corral::Thread<>* callingThread;

  public:
    corral::Task<> run() {
        callingThread = corral::Thread<>::current();
        co_await barrier.scope([&]() -> corral::Task<> {
            co_await acceptorLoop(); // see above
        });
    }

  private:
    void handleThing(Thing th) {
        callingThread->post(barrier.get(), [th] {
            // this happens in the thread which called `MyServer::run()`
            doHandleThing();
        });
    }
};
```

Here we can be sure that once `run()` completes, no more things remain to
be handled, and the server object is safe to tear down.

If the barrier is not open, its `get()` will return a default-constructed
ticket (which converts to `false`), not valid for `post()`ing. In the
example above this cannot happen (we only `post()` things from within the
I/O coroutine, which runs within the barrier scope), but in other cases it
may be necessary for the caller to check whether the obtained ticket is
invalid, and handle such a case.

One example of such a scenario may be if a class has a member variable
which is only to be touched by its I/O thread during the regular lifetime,
but can be modified by the calling thread otherwise:

```cpp
class MyObject {
    corral::Channel<Thing> outbox{64}; // not thread-safe; can only
                                       // be manipulated by one thread at a time

    corral::ThreadBarrier<> barrier;
    corral::Thread<>* thread = nullptr;

  public:
    corral::Task<void> run(corral::Thread<>& thr) {
        thread = &thr;
        co_await barrier.scope([&]() -> corral::Task<> {
            co_await thr.call([&]() -> corral::Task<> {
                while (auto thing = co_await outbox.receive()) {
                    // send the thing
                }
            });
        });
    }

    void enqueueThing(Thing thing) {
        if (auto ticket = barrier.get()) {
            // run() running; ship the thing to the thread
            thread->post(std::move(ticket),
                         [this, thing = std::move(thing)]() mutable {
                             outbox.trySend(std::move(thing));
                         });
        } else {
            // object idle; safe to push to `outbox` from the main thread
            // (assuming this is not called from multiple threads)
            outbox.trySend(std::move(thing));
        }
    }
};
```

A barrier is not tied to any particular thread; the same barrier may be
used to post messages to multiple different threads.

If a `post()`ed callable throws an exception, the exception is re-raised
out of `barrier.scope()`; this also causes the scope to cancel prematurely.
Any subsequent errors are lost.

Similarly to `Thread::call()`, `Thread::post()` may post messages to the
calling thread (as shown in the example above). In such a case, invocation
of the callable is delayed until the current piece of work completes, so
the caller runs uninterrupted. This delay is more expensive if `post()` is
called outside of an asynchronous context, say, from a bare event handler
attached to the event loop, which corral knows nothing about:

```cpp
asioSocket.async_read_some(asio::buffer(buf), [](auto ec, size_t len) {
    thr->post(barrier.get(), [len]{ onDataRead(len); });
});
```

Here corral has to synthesize a full thread hop. To reduce this overhead,
wrap such an event handler in `Thread::enter()`:

```cpp
asioSocket.async_read_some(asio::buffer(buf), [](auto ec, size_t len) {
    AsioThread::enter([&]{
        thr->post(barrier.get(), [len]{ onDataRead(len); });
    });
});
```

A utility class, `ThreadPtr`, combines a pointer to a thread and a ticket
obtained from a barrier, thus encapsulating a valid target to `call()` or
`post()` to.

!!! note
    Tickets can be retained and reused, but a barrier scope won't complete
    while a valid ticket (or, transitively, a `ThreadPtr`) exists, so
    tickets are meant to be short-lived. Storing a ticket in a member
    variable of a class may result in a deadlock.


## Thread layouts

### Single-threaded environments

There may be environments where multithreading is not available, or is
undesirable for performance reasons (in certain single-threaded build
setups, the compiler may be told to optimize away all mutexes, atomics,
etc.). `corral::Thread` is still usable in such setups: naturally, new
threads cannot be created (the `Thread` class loses its only public
constructor), but the main thread (implicitly created through
`corral::runThreaded()`) is still available, and can send messages to
itself.

!!! note
    By default, corral checks the `__STDCPP_THREADS__` macro (pre-defined by
    all major compilers in relevant build setups) to figure out whether
    threading is available, but this can be overridden by `#define`ing
    `CORRAL_HAS_MULTITHREADING` to 1 (or 0) to explicitly enable (or
    disable) multithreading support.

This allows for classes which may (or may not) offload parts of their work
to supporting threads if available, but remain usable in single-threaded
environments. Such classes typically have their main `Task<> run()` method
take an explicit argument denoting the thread on which they are going to
run:

```cpp
class MyClass {
  public:
    corral::Task<void> run(AsioThread* thr) {
        callingThread = corral::Thread<>::current();
        co_await barrier.scope([&]() -> corral::Task<> {
            co_await thr->call(&MyClass::doRun, this);
        });
    }

  private:
    corral::ThreadBarrier<> barrier;
    corral::Thread<>* callingThread;

    corral::Task<void> doRun() {
        // ...do I/O...
        // use `callingThread->call()` or `post()` to ship things
        // back to the calling thread
    }
};
```

Here `MyClass` can take advantage of another thread if it's available, but
can still be passed `AsioThread::current()` to do I/O right in the main
thread.


### Heterogeneous threads

A corral program may have multiple threads driving event loops of different
types, and such threads may send messages to each other. This makes it
easier to stitch different async frameworks together within a program,
without having to write bridging code yourself. For example, you may have a
Qt program with a pocket of asynchronous I/O done by asio, with transparent
handling of cancellation between different event loops:

```cpp
corral::Thread<asio::io_context> asioThread;
corral::Task<> someHeavyIoTask();

// somewhere:
nursery.start([&]() -> corral::Task<> {
    co_await corral::anyOf(asioThread.call(someHeavyIoTask),
                           untilSignalled(cancelButton, &QPushButton::clicked));
});
```

`Thread<void>` (aliased `Thread<>`) is an event-loop-agnostic abstract base
class for any `Thread<EventLoopT>`. It still exposes the `call()` and
`post()` methods, so it can be used for virtually any interaction between
threads.

In a heterogeneous setup, `Thread<EventLoopT>::current()` returns `nullptr`
if the current thread's event loop type does not match the template
argument (and `currentEventLoop()` must not be called in that case). On the
other hand, `Thread<void>::current()` never returns `nullptr` (provided it's
called from within a corral thread), but `Thread<void>` does not expose
`currentEventLoop()`.


### Thread suspension

Corral provides `Thread::suspendAll()`, an option to suspend all threads in
safe suspension points (i.e. not in the middle of handling any messages or
reacting to any events), thus giving the caller a consistent view of the
entire program state. This may be used before collecting a task tree
(through `corral::dumpTaskTree()`), which can then safely traverse the tree
across suspended threads, or before a `fork()` call, so the child starts
from a consistent state.

Internally, `suspendAll()` schedules suspension requests on all known
`Thread` objects, and then blocks the calling thread until they all park.
The similar `Thread::asyncSuspendAll()` is expressed as an awaitable, so the
calling thread can do other things while other threads are parking
themselves.

Note that suspending the thread universe (regardless of flavor) is quite a
costly operation, and should not be used liberally; it is primarily a
debugging aid.


## CPU-bound work

Some applications have CPU-bound tasks which would impact performance or
responsiveness if forced to share a thread with I/O. For example, a
BitTorrent client needs to repeatedly hash incoming data to verify its
integrity, and one might want to offload such hashing onto a dedicated pool
of threads.

For this there is a `CpuThreadPool` class. It provides one `run()` method
(similar to the flavor of `Thread::call()` which takes a non-asynchronous
callable), which likewise suspends the caller until the function is executed
on a thread in the pool and delivers the result. Similarly, `CancelToken`
may be used in the child callable to check for cancellation requests.

```cpp
asio::io_context io;
corral::CpuThreadPool threadPool(io, /*threadCount = */ 8);

SHA256 hash = co_await threadPool.run([&]{
    return calcSHA256({data.get(), hdr.DataSize});
});
```

Unlike regular `Thread`s, all threads in a `CpuThreadPool` dequeue from a
shared submission queue, and `run()` doesn't target individual threads
within the pool. The workers do not run event loops of their own, so
`run()` can only take regular (non-asynchronous) functions.

`CpuThreadPool` can be constructed with a zero thread count, in which case
it runs submitted functions inline. There is also a
`DegenerateCpuThreadPool` class, which is API-compatible with
`CpuThreadPool`, but always runs tasks inline (and does not depend on the
threading support in the standard library, like `<thread>`). This may be
helpful in scenarios like "run a task in a thread pool if compiled on a
platform with multithreading support, or inline otherwise".


## Wiring the event loop

Both `Thread` and `CpuThreadPool` need a thread-safe way to notify the
thread owning an event loop that there is something for it to do (such as a
message or a result to deliver). Since corral is not tied to any specific
event loop, a bit of glue must be provided to teach it how to schedule a
callback on that thread.

This is done by specializing `corral::ThreadNotification` for your event
loop. Its member function `void post(EventLoop&, void (*fn)(void*), void*
arg)` must arrange for `fn(arg)` to be called soon in the thread running
the event loop. (For convenience, all arguments will also be passed to the
class constructor, with the same values they will have in `post()`.)

One universally applicable approach is opening a self-pipe and subscribing
to events on its read end from the event loop, but the majority of event
loops provide an easier-to-use option, such as `asio::post()`, or
`QMetaObject::invokeMethod(..., Qt::QueuedConnection)`.


## Other synchronization primitives

Corral provides a number of synchronization primitives meant to organize
interaction between coroutines (semaphores, channels, events, parking lots,
etc.). All these primitives are purposefully _not_ thread-safe and cannot
be used across threads; an attempt to do so is UB.

If you need to reach such a primitive from another thread, the right course
of action is to give the primitive a thread affinity, and use
`Thread::call()` (or `post()`) to consolidate all interaction with it in the
owning thread:

```cpp
corral::Value<int> anInt;
corral::Thread<>* theThread = corral::Thread<>::current();

// Not thread-safe; can only be used in a designated thread:
void setInt() { anInt = 42; }
corral::Task<> waitForInt() { co_await anInt.untilEquals(43); }

// Thread-safe; can be used by any thread:
void safeSetInt() { theThread->post(barrier.get(), [&] { anInt = 42; }); }
corral::Task<> safeWaitForInt() {
    co_await theThread->call([&]() -> corral::Task<> {
        co_await anInt.untilEquals(43);
    });
}
```

Note, however, that `safeSetInt()` requires either a barrier or promotion
to an async function.
