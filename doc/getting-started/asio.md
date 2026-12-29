# ASIO support

Corral ships with ready-made integration for Asio, in both its Boost and
standalone flavors. Include one (or both) of:

```cpp
#include <corral/asio.h>             // Boost.Asio
#include <corral/asio-standalone.h>  // standalone Asio
```

The two can be used together in the same source file. Either header
provides the following.

## Completion tokens

`corral::asio_awaitable` is an Asio completion token which can be passed
to any `async_*()` operation to make it return a corral awaitable:

```cpp
boost::asio::steady_timer t(io_context);
t.expires_after(100ms);
co_await t.async_wait(corral::asio_awaitable);

std::size_t n = co_await sock.async_read_some(
        boost::asio::buffer(data), corral::asio_awaitable);
```

The result of the `co_await` expression is whatever the operation's
completion handler would have received after the leading `error_code`.
If the operation completes with an error, a `system_error` exception is
thrown.

`corral::asio_nothrow_awaitable` is the same, but never throws; instead,
the `error_code` is prepended to the result:

```cpp
boost::system::error_code ec = co_await t.async_wait(corral::asio_nothrow_awaitable);

auto [ec, n] = co_await sock.async_read_some(
        boost::asio::buffer(data), corral::asio_nothrow_awaitable);
```

Awaitables produced by either token support corral's cancellation: cancelling
the awaiting task cancels the underlying Asio operation through its
cancellation slot.

!!! note
    This is not limited to Asio itself. Any third-party library which is based on Asio
    and whose async operations take Asio-compatible completion tokens (and support
    Asio-style cancellation through cancellation slots) is natively supported
    and can be used with corral. Examples include
    [boost.beast](https://www.boost.org/doc/libs/latest/libs/beast/doc/html/index.html) (for HTTP),
    [boost.mysql](https://www.boost.org/doc/libs/latest/libs/mysql/doc/html/index.html) and
    [boost.redis](https://www.boost.org/doc/libs/latest/libs/redis/doc/html/redis/index.html)
    (for interacting with DBMSes).

## Event loop integration

`EventLoopTraits` is specialized for `io_context`, so it can be passed
directly to `corral::run()`:

```cpp
boost::asio::io_context io_context;
corral::run(io_context, asyncMain());
```

`ThreadNotification` is specialized as well, so `corral::Thread` and
`corral::CpuThreadPool` can deliver messages and results to an `io_context`;
see [Multithreading](../guides/multithreading.md).

!!! warning
    Do not call `io_context.run()` from other threads on an `io_context` that has
    been passed to corral. Asio supports running one `io_context` from multiple
    threads, but corral does not.

## Timers

`corral::sleepFor()` wraps a `steady_timer` into an awaitable that
completes after the given delay, and is cancellable:

```cpp
co_await corral::sleepFor(io_context, 100ms);
```

## Examples

The [`examples/`](https://github.com/hudson-trading/corral/tree/master/examples) directory
of the source tree contains several complete Asio-based programs, showcasing
interaction with Asio, concurrent I/O, task cancellation and racing.
