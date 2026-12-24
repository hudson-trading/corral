# Introspection and Executor

## `collectAsyncStackTrace()`

```cpp
template <std::output_iterator<uintptr_t> OutIt>
OutIt collectAsyncStackTrace(OutIt out);
```
Produces an async stack trace, reflecting the series of program
addresses at which `co_await` expressions led to the currently running
task.

Successive addresses are written as `uintptr_t` to `*out++`, with the
innermost one (most recent `co_await`) first.
They can be converted to human-readable function names or source locations
using a tool such as `addr2line` or `backtrace_symbols()`.


## `dumpTaskTree()`

```cpp
struct TreeDumpElement {
    std::variant<uintptr_t /*pc*/,
                 const char* /*name*/,
                 const std::type_info* /*type*/> value;
    const void* ptr;
    int depth;
};

template <std::output_iterator<TreeDumpElement> OutIt>
Awaitable<OutIt> auto dumpTaskTree(OutIt out);
```
Produces the entire task tree for the current async "universe"
(corresponding to a single `Executor`).

This will show every async task in your program if you run it underneath
`corral::run()`, but if you run it underneath an `UnsafeNursery` then it
will only show tasks underneath that same nursery.

Successive tree nodes are written in preorder as `TreeDumpElement`s to
`*out++`; use `TreeDumpElement::depth` to tell whether a node's successor
is its child, sibling, or parent. Each `TreeDumpElement` contains one of:
the program address of a `co_await` statement in an async function;
a textual name describing an awaitable that implements
`await_introspect()`; or a `std::type_info*` indicating the type
of an awaitable that does not implement `await_introspect()`.
`ptr` holds the address of the coroutine frame or the awaitable.


## `annotate()`

```cpp
template<Awaitable T>
Awaitable auto annotate(std::string annotation, T&&);
```
Allows annotating the awaitable with a custom string to appear
in the async task tree (see above).

The tree will have an artificial node with a matching name, with the
only child being the wrapped awaitable.


## `Executor`

```cpp
class Executor {
  public:
    void runSoon(std::invocable auto fn);
    void drain();
    void capture(std::invocable<> auto&& fn);
};

Awaitable<Executor*> auto getExecutor();
```

A runner for task steps and other operations that shouldn't nest.
This is a relatively low-level interface which is widely used internally
but is rarely needed by end users; see `corral/Executor.h` for more on
its model and rationale.

There are two ways to get hold of the executor:

* Within a task: `Executor* ex = co_await corral::getExecutor();`

* For an awaitable: implement the optional method
  `void await_set_executor(Executor*) noexcept`, which corral will call before
  `await_suspend()` if it's defined.

### `getExecutor()`
```cpp
Awaitable<Executor*> auto getExecutor();
```
Returns the executor the current task is running on.

### `runSoon()`
```cpp
void Executor::runSoon(std::invocable auto fn);
```
Adds `fn()` to the list of operations to run.

It will run immediately unless an executor is already running, in which
case it will be executed on the next executor loop.

The passed-in lambda can have up to one pointer worth of context, and must
be trivially copyable and destructible (typically it would capture one variable
by reference).

### `drain()`
```cpp
void Executor::drain();
```
Immediately executes everything that has been scheduled so far.

Unlike `runSoon()`, this method won't worry about nesting of operations, so you
can use it to violate the rule that tasks only switch at a `co_await`.

### `capture()`
```cpp
void Executor::capture(std::invocable<> auto&& fn);
```
Synchronously runs `fn()`, then immediately runs everything that it scheduled
on the executor before returning.

Second-order effects, i.e., operations that were scheduled due to running
the operations that were scheduled by `fn()`, are added to the executor
like normal and will not necessarily run before `capture()` returns.

This method can be used to violate the rule that tasks only switch at a
`co_await`; see the implementation of `CBPortal` for a rare example of
circumstances that might necessitate it.
