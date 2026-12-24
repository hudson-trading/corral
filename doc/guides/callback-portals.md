# Callback portals

As outlined in [Writing custom awaitables](custom-awaitables.md), the preferred way to adapt
a callback-style asynchronous operation is to wrap it into an awaitable
object. However, if that's not feasible, corral provides a general-purpose
bridging mechanism that allows a task to wait for a callback to be invoked.

Let's suppose we want to write yet another echo server, but we're
constrained (for illustrative purposes) to use an existing interface
to listen for new connections. It has the signature:

```cpp
Listener doListen(int port, std::function<void(int /*newFD*/)> cb);
```

— with the semantics that, as long as the `Listener` remains in scope,
`cb` will be called for each new connection accepted.

With a little help from `corral::CBPortal`, we can arrange to consume
this stream of incoming connections in an async task:

```cpp
// defined elsewhere to handle a single connection
corral::Task<void> serve(int fd);

corral::Task<void> listen(int port) {
    CORRAL_WITH_NURSERY(n) {
        corral::CBPortal<int> cbp; // callback takes (int)
        std::optional<Listener> listener;

        // Set up the portal and wait for the first CB invocation
        int fd = co_await corral::untilCBCalled([&](auto cb) {
            listener = doListen(port, cb);
        }, cbp);

        while (true) {
            n.start(serve, fd);
            // Wait for another invocation
            fd = co_await cbp;
        }
    };
}
```

`untilCBCalled()` accepts an "initiator function" (a lambda) and passes
it a "bridge callback" (a small trivially-copyable callable object,
suitable for efficient assignment to `std::function` or whatever other
callback type you might have available). The bridge callback has one
parameter for each template argument of the corresponding `CBPortal`,
and each invocation of the bridge callback will resume the task
that's waiting on the `CBPortal`, with the bridge callback arguments
becoming the result of the `co_await` expression, wrapped in a `std::tuple`
if there are multiple of them. The initiator function's job is to
arrange for the bridge callback to be called. The unusual signature
of `untilCBCalled()`, where you pass a callback that accepts a callback,
is necessary to support situations where the bridge callback is invoked
synchronously from the initiator function, as many callback-oriented
APIs like to do.

The bridge callback is passed by reference, and the referent remains
valid for as long as the `CBPortal` does. This makes it easy(ish) to
interface with C-style APIs that take arguments
`void (*cb)(void* /*cookie*/)`, `void* cookie`:

```cpp
void doSomething(void (*cb)(void*, int /*x*/, int /*y*/), void* cookie);

corral::CBPortal<int, int> cbp;
auto [x, y] = co_await corral::untilCBCalled([&]<class CB>(CB& cb) {
    doSomething(
        +[](void* arg, int x, int y) { (*(CB*)arg)(x, y); },
        &cb);
}, cbp);
```

This is a lowish-level interface with some unavoidable sharp
edges. Some things to keep in mind:

* The bridge callback must be invoked once per `co_await` expression on
  the portal, plus once for the initial call to `untilCBCalled()`.
  Fewer invocations will cause the awaiting task to hang, while extra
  calls will likely result in a use-after-free error.

* Remember that the task that created the `CBPortal` can be cancelled at
  any time. It must arrange for this cancellation to prevent any further
  calls to the bridge callback; if this is impossible, it can refuse
  cancellation using the `corral::noncancellable()` wrapper.
  In the example above, we were careful to construct the `Listener`
  object after the `CBPortal` so that it would be destroyed beforehand.
  In other cases, it may be necessary to use a scope guard (`gsl::finally`
  or equivalent) to perform the cancellation.

* In many callback-based APIs that make multiple calls, the callback
  can be invoked multiple times sequentially without yielding control,
  so the task that's receiving the calls must be prepared to handle
  that.  If the task waits on something other than the portal while
  the portal is active, it might miss calls; the portal only
  internally stores one call's worth of arguments, and even those might
  be stale if not consumed immediately (if they contain references
  to data that doesn't outlive the callback invocation).

If an asynchronous operation accepts multiple callbacks (perhaps it
returns values and errors via different channels), you can pass multiple
`CBPortal`s to `untilCBCalled()`. The return type of `untilCBCalled()`
becomes a `std::tuple` of `std::optional`s of the result types of each
individual portal (as with `anyOf()`), and the initiator function
receives one bridge callback per portal as separate arguments.
Subsequent callback invocations can be retrieved
through `co_await corral::anyOf(cbp1, cbp2, ...)`.

If you only need to wait for one call, you can skip the `CBPortal` and
just write:

```cpp
void doSomething(std::function<void(int /*x*/, int /*y*/)> resultCB);

auto [x, y] = co_await corral::untilCBCalled(
        [&](std::function<void(int, int)> cb) {
            doSomething(cb);
        });
```

In this formulation, the signature(s) of the bridge callback(s) are
inferred from the parameter(s) of the initiator lambda, which
precludes using a generic lambda. If you need to capture a reference to
the callback, as was done in the "C-style" example above, you can write:

```cpp
void doSomething(void (*cb)(void*, int /*x*/, int /*y*/), void* cookie);

using CBType = corral::CBPortal<int, int>::Callback;
auto [x, y] = co_await corral::untilCBCalled([&](CBType& cb) {
    doSomething(
        +[](void* arg, int x, int y) { (*(CBType*)arg)(x, y); },
        &cb);
});
```

Since the version of `untilCBCalled()` without portal arguments
constructs the portal internally, it can't rely on a RAII guard in
the enclosing scope to make sure the callback is disabled before further
invocation if the parent task is cancelled. Instead, you must pass a
second lambda (the cancellation function) if you want the wait to be
cancellable. See the documentation in `corral/CBPortal.h` for more details.

Callback portals cover one direction of bridging: letting a task wait
for a callback. For the opposite direction, implementing a
callback-style interface on top of async functions when there is no
async parent to supervise them, see [Unsafe nurseries](unsafe-nurseries.md).
