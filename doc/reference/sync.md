# Synchronization primitives

## `Event`

```cpp
class Event {
    Event(Event&&) = delete;
    Event& operator=(Event&&) = delete;
  public:
    void trigger();

    Awaitable<void> auto operator co_await();
    Awaitable<void> auto get();
    bool get() const noexcept;
    bool triggered() const noexcept;
};
```

A level-triggered event, capable of a one-time, one-way transition
from the "not triggered" to the "triggered" state. Tasks can wait for
the event to be in the triggered state.

### `trigger()`
```cpp
void Event::trigger();
```
Triggers the event, waking up all suspended tasks.

### `triggered()`
```cpp
bool Event::triggered() const noexcept;
```
Returns whether the event has been triggered.

### `operator co_await()`
```cpp
Awaitable<void> auto Event::operator co_await();
```
Awaiting on the event suspends the caller until it is triggered.

### `get()`
```cpp
bool Event::get() const noexcept;
Awaitable<void> auto Event::get();
```
Accessor for use in generic contexts.

The `Event` awaitable type is contextually convertible to bool, returning
the same value as `triggered()`. `get()` returns `triggered()` when run
on a const `Event`, or `operator co_await()` when run on a non-const `Event`.


## `ParkingLot`

```cpp
class ParkingLot {
    ParkingLot(ParkingLot&&) = delete;
    ParkingLot& operator=(ParkingLot&&) = delete;
  public:
    Awaitable<void> auto park();
    void unparkOne();
    void unparkAll();
    bool empty() const noexcept;
};
```

A wait queue for async tasks, which can also be used to implement an
edge-triggered event (i.e., waking up waiters when some condition *just
now occurred*, as opposed to `Event` which allows waiting for the condition to
*have occurred*). Some concurrency frameworks call this a condition variable,
but ours doesn't have an associated lock (with cooperative multitasking
it's generally not necessary).

### `park()`
```cpp
Awaitable<void> auto ParkingLot::park();
```
Suspends the caller until the next `unparkOne()` or `unparkAll()`.

### `unparkOne()`, `unparkAll()`
```cpp
void ParkingLot::unparkOne();
void ParkingLot::unparkAll();
```
Resumes one or all currently parked tasks; no-op if there aren't any.

Has no effect on any tasks `park()`ed afterwards.

### `empty()`
```cpp
bool ParkingLot::empty() const noexcept;
```
Returns whether there are no currently parked tasks.


## `Semaphore`

```cpp
class Semaphore {
    Semaphore(Semaphore&&) = delete;
    Semaphore& operator=(Semaphore&&) = delete;
  public:
    class Lock; // movable RAII guard

    explicit Semaphore(size_t initial = 1);
    size_t value() const noexcept;

    Awaitable<void> auto acquire();
    void release();
    Awaitable<Lock> auto lock();
};
```

A semaphore, which can also be used to implement a lock. It maintains
an internal counter, which is reduced by `acquire()` and increased
by `release()`, and is not allowed to go below zero. `acquire()` when
the counter is zero will block until it isn't, then decrement it.

### Constructor
```cpp
explicit Semaphore::Semaphore(size_t initial = 1);
```
Constructs a semaphore with the given initial value.

### `value()`
```cpp
size_t Semaphore::value() const noexcept;
```
Returns the current value.

### `acquire()`
```cpp
Awaitable<void> auto Semaphore::acquire();
```
Decrements the stored value, suspending the caller if it's zero.

### `release()`
```cpp
void Semaphore::release();
```
Increments the stored value, waking up one waiter if applicable.

### `lock()`
```cpp
Awaitable<Semaphore::Lock> auto Semaphore::lock();
```
Same as `acquire()`, but returns a RAII lock object which `release()`es
the semaphore when the lock is destroyed.


## `Shared<T>`

```cpp
template <class T>
class Shared {
  public:
    Shared();
    Shared(T&&);
    Shared(std::in_place_t, auto&&... args);

    T* get() const;
    explicit operator bool() const;
    T& operator*() const;
    T* operator->() const;

    bool closed() const noexcept;

    Awaitable auto operator co_await();
    Awaitable auto asOptional();
};
```

A "shared task" which wraps a task so it can be awaited by multiple
coroutines concurrently. `T` is the type of the awaitable for the
task, which would typically be some `corral::Task<R>`, but other awaitable
types are also supported.

### Constructors
```cpp
Shared<T>::Shared(T&&);
Shared<T>::Shared(std::in_place_t, auto&&... args);
```
Wraps the given awaitable, or constructs one in place.

The in-place constructor is suitable for non-movable awaitable types.

### Accessors
```cpp
T* Shared<T>::get() const;
explicit Shared<T>::operator bool() const;
T& Shared<T>::operator*() const;
T* Shared<T>::operator->() const;
```
Pointer-like accessors to the shared awaitable object.

### `closed()`
```cpp
bool Shared<T>::closed() const noexcept;
```
Returns whether the shared task has been cancelled (because all of its
awaiting tasks were cancelled), so that no value will be available to
any further awaiters.

### `operator co_await()`
```cpp
Awaitable auto Shared<T>::operator co_await();
```
Suspends the caller until the shared task completes.

The first awaiting task will start it running.
Cancellation of this awaitable succeeds immediately and has no
effect on the shared task if there are other awaiting tasks still active.
Cancellation of the last awaiting task will cancel the shared task
and wait for it to complete.

If more awaiters join the shared task after the decision to cancel it
has already been made, they will cause an assertion failure since there
is no way to construct a return value for them to use. Use `asOptional()`
to guard against this possibility.

### `asOptional()`
```cpp
Awaitable auto Shared<T>::asOptional();
```
Same as above, except that if the decision to cancel the shared
task was made before this awaiter started awaiting, it will receive
a result of `std::nullopt` instead of an assertion failure.


## `Value<T>`

```cpp
template <class T>
class Value {
    Value(Value&&) = delete;
    Value& operator=(Value&&) = delete;

    class Comparison;

  public:
    Value();
    explicit Value(T value);

    const T& get() const noexcept;
    operator const T&() const noexcept;

    void set(T value);
    Value& operator=(T value);
    T modify(std::invocable<T&> auto&& fn);

    Awaitable<T> auto untilMatches(std::invocable<const T&> auto&& pred);
    Awaitable<T> auto untilEquals(T expected);

    Awaitable<std::pair<T, T>> auto untilChanged(
        std::invocable<const T&, const T&> auto&& pred);
    Awaitable<std::pair<T, T>> auto untilChanged(T from, T to);
    Awaitable<std::pair<T, T>> auto untilChanged();

    T operator++();
    T operator++(int);
    T operator+=(auto&&);
    // ...etc...

    Comparison operator==(auto&&);
    bool operator==(auto&&) const;
    // ...ditto for other comparisons...

    auto operator<=>(auto&&) const;
};

template<class T>
class Value<T>::Comparison {
  public:
    operator bool() const;
    friend Awaitable auto until(Comparison&&);
};
```

A variable that allows tasks to block until its value, or a transition
thereof, satisfies a given condition.

### `get()`, `set()`
```cpp
const T& Value<T>::get() const noexcept;
Value<T>::operator const T&() const noexcept;
void Value<T>::set(T value);
Value<T>& Value<T>::operator=(T value);
```
Get or set the value.

### `modify()`
```cpp
T Value<T>::modify(std::invocable<T&> auto&& fn);
```
Modifies the value in-place.

### `untilMatches()`
```cpp
Awaitable<T> auto Value<T>::untilMatches(std::invocable<const T&> auto&& pred);
```
Suspends the caller until the stored value matches the predicate
(or resumes immediately if it already does).

The awaitable's result is the value that matched the predicate.
Note that the value stored in the `Value` object might have been further
changed (and might not match the predicate anymore) before the resumed task
had a chance to observe it.

If the predicate throws when tested against a later change, the exception
is raised in the awaiting task rather than in the code changing the value.

### `untilEquals()`
```cpp
Awaitable<T> auto Value<T>::untilEquals(T value);
```
Suspends the caller until the stored value equals `value`,
or resumes immediately if it already does.

Caveats under `untilMatches()` apply here too.

### `untilChanged()`
```cpp
Awaitable<std::pair<T, T>> auto Value<T>::untilChanged(
    std::invocable<const T&, const T&> auto&& pred);
```
Suspends the caller until a transition of the stored value
satisfies `pred(old, new)`.

The awaitable's result is a pair of the old and new values that satisfied
the predicate. Note that the value may have changed further before the
task could be resumed. As with `untilMatches()`, exceptions from the
predicate are raised in the awaiting task.
<br/><br/>

```cpp
Awaitable<std::pair<T, T>> auto Value<T>::untilChanged(T from, T to);
```
Same as above, but waits for a transition from `from` to `to`.
<br/><br/>

```cpp
Awaitable<std::pair<T, T>> auto Value<T>::untilChanged();
```
Same as above, but waits for any nontrivial transition (change from
`x` to `y` where `x != y`).

### Arithmetic operators
```cpp
T Value<T>::operator++();
T Value<T>::operator++(int);
T Value<T>::operator+=(auto&&);
// ...etc...
```
Proxies the operator to the underlying value, triggering any awaiters
as appropriate.

### Comparison operators
```cpp
Value<T>::Comparison Value<T>::operator==(auto&& rhs);
// ...etc...

Awaitable<void> auto until(Value<T>::Comparison);
Value<T>::Comparison::operator bool() const;
```
Returns a proxy object which is convertible to bool (`bool b = (v == 42)`)
or can be turned into an awaitable through the `until()` friend function
(`co_await until(v == 42)`).
<br/><br/>

```cpp
bool Value<T>::operator==(auto&& rhs) const;
// ...etc...
```
Proxies the comparison to the underlying value.


## `Channel<T>`

```cpp
template <class T>
class Channel {
  public:
    Channel();
    explicit Channel(size_t maxSize);

    bool closed() const noexcept;

    //
    // READING
    //

    size_t size() const noexcept;
    bool empty() const noexcept;

    class ReadHalf;
    ReadHalf& readHalf();

    // Blocking

    Awaitable<std::optional<T>> auto receive();

    template <std::output_iterator<T> It>
    Awaitable<It> auto
    receive(It out, size_t n = std::numeric_limits<size_t>::max());

    template <std::ranges::output_range<T> R>
    Awaitable<size_t> auto receive(R&& dst);

    // Non-blocking

    std::optional<T> tryReceive();

    template <std::output_iterator It>
    It tryReceive(It out, size_t n = std::numeric_limits<size_t>::max());

    template <std::ranges::output_range<T> R>
    size_t tryReceive(R&& dst);


    //
    // WRITING
    //

    void close();

    size_t space() const noexcept;
    bool full() const noexcept;

    class WriteHalf;
    WriteHalf& writeHalf();

    // Blocking

    template <class U> Awaitable<bool> auto send(U&&);

    template <std::input_iterator It>
    Awaitable<It> auto send(It begin, It end);

    template <std::ranges::input_range R>
    Awaitable<size_t> auto send(R&& range);

    // Non-blocking

    template <class U> bool trySend(U&&);

    template <std::input_iterator It>
    It trySend(It begin, It end);

    template <std::ranges::input_range R>
    size_t trySend(R&& range);
};
```

An ordered communication channel for sending objects of type `T` between tasks.

Channel provides an option to enqueue (or dequeue) multiple elements in one
awaiting operation, which may have a performance benefit in certain scenarios.
Note, though, that the channel can disseminate written elements arbitrarily
among concurrent reads (or likewise, for bounded channels, channel space
freed by a read among concurrent writes). When enqueuing multiple elements
in a channel, make sure that each such element can be handled in isolation
(without any context of previously received elements), or that there is only
one reader and one writer for the channel.

### Constructors
```cpp
explicit Channel<T>::Channel(size_t maxSize);
```
Constructs a bounded channel, capable of holding up to `maxSize` objects
not yet received.

An attempt to send further objects will block the calling
task until some objects are retrieved from the channel.
Zero-sized channels are disallowed; even if a reader is always available,
every object must still go through the buffer, so a channel with `maxSize == 0`
would be unusable.
<br/><br/>

```cpp
Channel<T>::Channel();
```
Constructs an unbounded channel, whose `send()` never blocks; its underlying
buffer can grow dynamically as needed.

### `send()`
```cpp
Awaitable<bool> auto Channel<T>::send(std::convertible_to<T> auto&&);
```
Delivers an object to the channel.

If the channel is closed (or becomes closed while waiting for buffer space),
returns false. Otherwise, returns true once the object has been accepted,
which may not be immediate if a bounded channel's buffer is full.
<br/><br/>

```cpp
Awaitable<It> auto Channel<T>::send(It begin, It end);
```
Delivers multiple objects to the channel, moving them more efficiently
(using `memcpy()`) if appropriate.

Suspends the caller if the (bounded) channel is full, but may send fewer
elements than desired if remaining channel capacity is less than the size
of the range. Returns an iterator to the first unsent element (or `end`
if all elements were sent), or `begin` if the channel is closed.
<br/><br/>

```cpp
Awaitable<size_t> auto Channel<T>::send(std::ranges::input_range<R> auto&& range);
```
Same as above, but takes a range, and returns the number of sent elements.

### `trySend()`
```cpp
bool Channel<T>::trySend(std::convertible_to<T> auto&&);
It Channel<T>::trySend(It begin, It end);
size_t Channel<T>::trySend(std::ranges::input_range<R> auto&& range);
```
Non-blocking versions of `send()`.

May send zero elements if the channel is closed, or if no space is
available in a bounded channel.

### `close()`
```cpp
void Channel<T>::close();
```
Indicates that no further objects will be sent through the channel.

Any queued `send()` and `receive()` tasks will complete with a result that
indicates failure. Objects already accepted by the channel remain available
for future calls to `receive()` or `tryReceive()`.

### `closed()`
```cpp
bool Channel<T>::closed() const noexcept;
```
Returns whether `close()` has been called on the channel.

### `receive()`
```cpp
Awaitable<std::optional<T>> auto Channel<T>::receive();
```
Retrieves and returns an object from the channel, suspending the caller
if no objects are immediately available.

Returns `std::nullopt` if the channel is closed and all of its objects
have been consumed.
<br/><br/>

```cpp
Awaitable<It> auto Channel<T>::receive(
    It dst, size_t n = std::numeric_limits<size_t>::max());
```
Retrieves multiple objects from the channel, storing them in an output range
beginning at `dst`, and returns an iterator to the end of the range.

If `n` is specified, retrieves up to `n` elements.
Suspends the caller until at least one element has been received, or until
the channel is closed (in which case returns `dst`).
<br/><br/>

```cpp
Awaitable<size_t> auto Channel<T>::receive(std::ranges::output_range<T> auto&& dst);
```
Same as above, but takes a range, and returns the number of retrieved elements.

### `tryReceive()`
```cpp
std::optional<T> Channel<T>::tryReceive();
It Channel<T>::tryReceive(It dst, size_t n = std::numeric_limits<size_t>::max());
size_t Channel<T>::tryReceive(std::ranges::output_range<T> auto&& dst);
```
Non-blocking versions of `receive()`.

May return zero elements (`std::nullopt`, `dst`, or `0`) if no objects
are currently available.

### `size()`
```cpp
size_t Channel<T>::size() const noexcept;
```
Returns the number of objects immediately available to read from this channel,
i.e., the number of times in a row you can call `tryReceive()` successfully.

Note that reading awaitables in scope may claim elements for themselves,
so `size()` may report fewer elements than are physically present in the channel.

### `empty()`
```cpp
bool Channel<T>::empty() const noexcept;
```
Returns true if there are no objects immediately available, i.e., whether
`tryReceive()` would return `std::nullopt`.

### `space()`
```cpp
size_t Channel<T>::space() const noexcept;
```
Returns the amount of free space in the channel buffer, i.e., the number of times
in a row you can call `trySend()` successfully.

Returns 0 for closed channels, and `std::numeric_limits<size_t>::max()`
for unbounded channels.

Note that writing awaitables in scope may claim free space for themselves,
so `space()` may indicate less space than there is in the channel.
Also, due to the above, `size() + space()` would not necessarily sum up
to the original channel capacity.

### `full()`
```cpp
bool Channel<T>::full() const noexcept;
```
Returns true if there is no free space in the channel buffer (or the channel
is closed), i.e., whether `trySend()` would fail.

### `readHalf()`, `writeHalf()`
```cpp
Channel<T>::ReadHalf& Channel<T>::readHalf();
Channel<T>::WriteHalf& Channel<T>::writeHalf();
```
Returns a reference to a subobject that exposes only the read-related methods,
or only the write-related methods, of the channel.

These are defined as base classes of `Channel`, so a `Channel<T>&` is also
implicitly convertible to them. Accepting a `ReadHalf&` as a parameter can
be used to indicate (and guarantee) that the channel is only read from,
but not written to; and vice versa for `WriteHalf`.
