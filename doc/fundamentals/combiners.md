# Combiners

## `allOf()`

We've already seen the `allOf()` combiner
in the [Getting started](../getting-started/first-async-function.md) section;
it accepts a series of awaitables representing child tasks, runs all of them
concurrently, and returns a tuple of the results.

```cpp
corral::Task<int> handleThing(const Thing&);

corral::Task<int> handleThreeThings(const Thing& a,
                                    const Thing& b,
                                    const Thing& c) {
    auto [ra, rb, rc] = co_await corral::allOf(handleThing(a),
                                               handleThing(b),
                                               handleThing(c));
    co_return ra + rb + rc;
}
```


## `anyOf()`

Another potentially useful combiner is `anyOf()`, which also runs multiple
tasks concurrently, but when the first one completes,
it [_cancels_](cancellation.md) the rest.
In addition to the obvious use-case of running multiple tasks where you only
care about the first one that finishes, `anyOf()` can be used to implement
several different cancellation models:

* Attaching a timeout to a potentially long operation:
  ```cpp
  co_await corral::anyOf(somethingLong(),
                         corral::sleepFor(io_context, 3s));
  ```

* Attaching a `corral::Event` to make something externally cancellable:
  ```cpp
  corral::Event cancelEvent;
  co_await corral::anyOf(somethingLong(),
                         cancelEvent);
  // later, elsewhere:
  cancelEvent.trigger();
  ```

* Designing async functions (such as a TCP server's `accept()` loop) to run
  forever, and combining them with an awaitable that completes upon receipt
  of a signal (such as `boost::asio::signal_set`) in order to produce a
  clean shutdown on SIGTERM.

`anyOf()` returns a tuple of optional results; typically only one of the
optionals will be engaged, but it is possible for multiple tasks to produce
results close enough to simultaneously that the cancellation provoked by
the first result is too late to preempt the second.


## `mostOf()`

This is an advanced combiner, which behaves mostly like `allOf()`, except
for some subtleties regarding partially carried-out [cancellation](cancellation.md).

As already mentioned, if a combiner is cancelled, it proxies cancellation
further down to its children. Some of these children may confirm cancellation,
while other children might complete normally and produce a value,
which may or may not be safe to drop on the floor.

Combiners differ in how they handle such a case:

  - `anyOf()` returns a `tuple<optional<Ts>...>` and can convey the completion status
    of each child awaitable; so it resumes normally if at least _one_ child
    awaitable completed and produced a result.

  - `allOf()` returns a `tuple<Ts...>` and cannot synthesize its return value
    unless _all_ children completed normally and produced a value,
    so it confirms cancellation in such a case. In case of partial completion,
    any results produced by completed awaitables will be destroyed.

In rare cases such destruction might be infeasible, so corral provides a third
combiner, `mostOf()`. Like `allOf()`, it waits for all its children to complete,
but like `anyOf()` it returns `tuple<optional<Ts>...>`, and resumes normally
if at least one result is available.


## Tuple- and range-based combiners

All three aforementioned combiners come in two overloads: one that takes a
series of awaitables as arguments, and one that takes a range of
awaitables (such as a `std::vector`) as a single argument. The former
allows the types to vary but the quantity must be known at compile-time,
while the latter allows a runtime-variable quantity but requires all the
types to be the same.

However, if the number of child tasks is not known at compile time,
[nurseries](nurseries.md) may provide a better alternative.
