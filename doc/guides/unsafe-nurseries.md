# Unsafe nurseries

!!! warning
    _`Unsafe` is in the name for a reason!
    Caution is required to use unsafe nurseries correctly._

## Motivation

Sometimes, it's necessary to bridge callback-style code with async
tasks in the direction opposite to that of
[callback portals](callback-portals.md): writing an async function that
conforms to an existing callback-style interface.

Suppose we are given this interface for an abstract reader,
which we cannot change:

```cpp
class IReader {
  public:
    virtual void read(void* buf, size_t len,
                      std::function<void(ssize_t)> cb) = 0;
};
```

— and we're implementing a reader with some nontrivial logic
we'd rather express as an async function.

If you can use a [live object](../fundamentals/live-objects.md), this is pretty
easy; just start a task in your nursery that performs the operation
and then calls the callback:

```cpp
class MyReader : public IReader {
    corral::Nursery* nursery_ = nullptr;

    // complicated logic goes here:
    corral::Task<ssize_t> readImpl(void* buf, size_t len);

  public:
    corral::Task<void> run() { return corral::openNursery(nursery_); }

    void read(void* buf, size_t len, std::function<void(ssize_t)> cb) {
        nursery_->start([=]() -> corral::Task<> {
            try {
                ssize_t result = co_await readImpl(buf, len);
                cb(result);
            } catch (std::exception&) { cb(-1); }
        });
    }
};
```

This will work fine if there is an appropriate "parent object" for
`MyReader` that can arrange to run `MyReader::run()` and thus manage
the nursery. But if you're just starting out with using coroutines
in an existing system, you probably don't have a clean path of async
tasks all the way up to `main()`. In this situation, corral offers an
escape from the structured concurrency rules: an "**unsafe nursery**".

```cpp
class MyReader : public IReader {
    corral::UnsafeNursery nursery_;

    // complicated logic goes here:
    corral::Task<ssize_t> readImpl(void* buf, size_t len);

  public:
    // The event loop must be specified explicitly, since it can't
    // be inferred from the nursery's parent (there isn't one).
    // (The nursery doesn't directly use the event loop, but it needs
    // to be able to tell that its tasks are running "at the same time"
    // as other tasks that use this event loop.)
    MyReader(boost::asio::io_context& io) : nursery_(io) {}

    void read(void* buf, size_t len, std::function<void(ssize_t)> cb) {
        nursery_.start([=]() -> corral::Task<> {
            try {
                ssize_t result = co_await readImpl(buf, len);
                cb(result);
            } catch (std::exception&) { cb(-1); }
        });
    }
};
```


## Limitations

An unsafe nursery acts as a supervisor for an arbitrary number of tasks,
just like a regular nursery does. And it has a public constructor and
destructor, so you can store it in an ordinary member variable. But
as the name suggests, it requires you to carefully observe additional
invariants:

* If a task in the unsafe nursery throws an exception, there is nowhere
  to deliver it, so it will crash the entire program using `std::terminate()`.
  (This is similar to what happens with unhandled exceptions in `main()` or
  `std::thread`.)

* When the unsafe nursery is destroyed, it should not have any tasks
  left in it. If there are some, corral will make one last-ditch
  effort to cancel them; but the `UnsafeNursery` destructor can't yield
  to the event loop, so this will only succeed if everything in the
  nursery is synchronously cancellable. If any tasks remain active after
  this attempt, you'll get an assertion failure; if you're running
  without assertions enabled, you'll see undefined behavior when the
  tasks eventually complete and try to send their results to a nursery
  that no longer exists.

The latter requirement is the more insidious of the two, because it
is non-local: a task that cannot be cancelled immediately makes all
of its (transitive) parents non-immediately-cancellable as well. Whether
a task is safe to submit to an unsafe nursery therefore depends on
properties of all of its transitive children, which cannot be deduced
by looking at the task alone. Once an unsafe nursery is in play, a
change that looks perfectly fine in itself may break an unrelated piece
of code elsewhere.

Unsafe nurseries exist to violate the structured concurrency
semantics, in a somewhat controlled fashion, because in practice this
is sometimes necessary. Using them will make your program more
confusing and error-prone compared to propagating structured
concurrency semantics throughout. But engineering is all about
tradeoffs, and sometimes the tradeoffs for a particular application
favor the unsafe approach.

!!! warning
    Unsafe nurseries may _seem_ easier to use ("just construct
    an `UnsafeNursery` object and call its `start()` to kick off an asynchronous
    operation"), but that apparent ease comes at the price of having to deal with
    exactly those concurrency-related problems (outlined above) which corral addresses
    by the non-constructibility of regular nurseries.
    
    In our own codebase, each occurrence of `UnsafeNursery` must
    be accompanied by a written justification explaining how cancellability
    and error handling problems are addressed in this particular case.

## (Safer) teardown

### `join()`

As noted above, an unsafe nursery cannot be destroyed unless it is empty,
or all tasks it currently houses are synchronously cancellable. Corral
does, however, offer some assistance in ensuring this.

An unsafe nursery can be "adopted" into regular nursery semantics by
having another task do `co_await unsafeNursery.join();`. The task that
calls `join()` effectively becomes the nursery's new parent, waits for
all tasks in the nursery to exit and receives any exceptions they
raise, and ensures that no new tasks can be started in the nursery
after `join()` returns. If the joining task is cancelled, the tasks in
the nursery will be cancelled as well, and the joining task won't
resume until all the cancelled tasks have exited. If you can't arrange
to use `join()`, you will just need to be very careful about task
lifetimes.

> _Joining is a one-way transition of an unsafe nursery to a regular one;
> there is no way to "un-join" a joined unsafe nursery._

This offers a way to express nursery shutdown as an asynchronous operation:

```cpp
corral::Task<void> MyReader::shutDown() {
    co_await corral::anyOf(
        nursery_.join(), // adopt an unsafe nursery as a regular one...
        corral::yield    // ...and request its immediate cancellation
    );
}
```
Here `yield` completes immediately, so `anyOf()` will cancel `UnsafeNursery::join()`,
but `join()` itself won't complete until all tasks in the nursery complete
(either naturally or by confirming the cancellation); so one can be sure that once
`shutDown()` completes, the object can be safely destroyed.

Note, however, that a `shutDown()` function of this shape is itself noncancellable,
since there's no way to "un-cancel" a cancelling nursery. Also note that such
a nursery can no longer be reused (anything submitted to it will be outright
cancelled). If object reuse is required, you might want to store the nursery
in an `optional<>` or `unique_ptr<>`, and destroy and re-create it when appropriate.

### `asyncClose()`

Alternatively, one can `asyncClose()` a nursery. This function cancels
any tasks in the nursery (including those yet to be started), and accepts
a continuation callback, which will be invoked when the tasks complete
and the nursery is safe to destroy (such destruction can happen from
within the callback). This provides an option to implement asynchronous
destruction of an object featuring an `UnsafeNursery` if necessary:

```cpp
class MyReader : public IReader { // see above
    corral::UnsafeNursery nursery_;

  public:
    void asyncDestroy() {
        nursery_.asyncClose([this]() noexcept { delete this; });
    }
};
```

`asyncClose()` may also be helpful if the object can be destroyed
from within the completion callback of a regular operation, like
`cb(result)` in the snippet above. Since the task calling the callback
is currently running, it cannot be cancelled synchronously, so an attempt
to delete `MyReader` from within such a callback would trigger the assert
mentioned above. To accommodate a pattern like this, it's possible to
heap-allocate the `UnsafeNursery` (in order to be able to decouple
its lifetime from the lifetime of `MyReader`) and call `asyncClose()`
from the destructor of `MyReader`:

```cpp
class MyReader : public IReader { // see above
    std::unique_ptr<corral::UnsafeNursery> nursery_;

  public:
    MyReader(boost::asio::io_context& io):
        nursery_(std::make_unique<corral::UnsafeNursery>(io)) {}

    ~MyReader() {
        auto n = nursery_.release();
        n->asyncClose([n]() noexcept { delete n; });
    }
};
```

Note that in the latter case any tasks still running might retain a pointer
to `MyReader`, which is already destroyed; it's up to the user to guard
against any use-after-free errors.
