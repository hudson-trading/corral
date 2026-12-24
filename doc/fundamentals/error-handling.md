# Error handling

## Error policies

Whenever control fans out to multiple concurrently running coroutines, corral
needs to know whether a coroutine completed unsuccessfully, so it can arrange
premature cancellation of concurrently running coroutines and propagate the
error further up the stack. By default this happens through C++ exceptions;
however, there are code bases where C++ exceptions might be unavailable (say,
when running on bare metal), or disallowed for performance or historical
reasons, or by personal preference.

To that end, corral supports configurable _error policies_: traits classes which
can tell results of successful execution apart from errors, and wrap or unwrap
them as appropriate.

An error policy defines relations between three type categories:

  - an _error type_ (uniform for a policy), which holds an error (or a lack
    thereof);
  - a _value type_, which holds a result of a successful execution;
  - a _wrapped type_, which holds either a value or an error, and is typically
    returned by a function adhering to this error reporting policy.

— and allows conversion between the three:

  - `wrapValue()` converts a value type to the wrapped type;
  - `unwrapValue()` converts the wrapped type (holding a value) back to the
    value type;
  - `wrapError()` and `unwrapError()` likewise convert between the error type
    and the wrapped type.

— plus an additional `hasError()` function to test whether a value
of the error type actually holds an error.

> Note the discrepancy: corral will only call `unwrapValue()` on a wrapped
> object known to hold a value, but `unwrapError()` might be called on any
> wrapped object, regardless of whether it holds an error or a value. In the latter case,
> it is supposed to return a default-constructed error type, and `hasError()`
> on it should return false.

For example, for a chosen error type (like `std::error_code`), an error policy
for `std::expected<>` might look like

```cpp
struct StdExpectedErrorPolicy {
    using ErrorType = std::error_code;
    // value type: T
    // wrapped type: std::expected<T, ErrorType>

    static bool hasError(std::error_code ec) { return ec != std::error_code{}; }

    static auto wrapError(std::error_code ec) { return std::unexpected(ec); }
    static std::error_code unwrapError(const auto& v) {
        return v ? std::error_code{} : v.error();
    }

    template <class T> static std::expected<T, ErrorType> wrapValue(T&& t) {
        return std::forward<T>(t);
    }
    static std::expected<void, ErrorType> wrapValue() { return {}; }
    template <class W> static auto unwrapValue(W w) { return *w; }

    // Used where an error cannot be propagated any further
    [[noreturn]] static void terminateBy(std::error_code) { std::terminate(); }
    // Only used if exceptions are enabled; this policy does not expect any
    static std::error_code fromCurrentException() { std::terminate(); }
};
```

The full interface of an error policy is documented in the
`ApplicableErrorPolicy` concept in `corral/ErrorPolicy.h`.


## Using the policy

Once the policy is set up, it can be used in places where unsuccessful
completion of a child is meaningful — namely, in the
`anyOf()`/`allOf()`/`mostOf()` combiners, nurseries, and asynchronous scopes
(`corral::with()`).

### Combiners

Combiners may take an error policy as their (first) template argument:

```cpp
std::expected<int, std::error_code> f(int);

std::expected<
    std::tuple<
        std::optional<int>,
        std::optional<int>,
        std::optional<int>
    >,
    std::error_code
> any = co_await corral::anyOf<StdExpectedErrorPolicy>(f(2), f(3), f(5));

std::expected<
    std::tuple<int, int, int>,
    std::error_code
> all = co_await corral::allOf<StdExpectedErrorPolicy>(f(2), f(3), f(5));
```

As already mentioned, in either case, if any child task returns an error, any
running siblings are cancelled, and the error becomes the overall result of the
whole combiner.

Likewise, `corral::with()` can also take an explicit error policy argument.

### Nurseries

Corral provides `BasicNursery`, which takes an error policy as its template
argument; likewise, the `CORRAL_WITH_BASIC_NURSERY()` macro takes the error
policy as its first argument.

If a particular error policy is used uniformly throughout the code, it might
make sense to set up a typedef and a helper macro:

```cpp
#define WITH_STDEXP_NURSERY(x) CORRAL_WITH_BASIC_NURSERY(StdExpectedErrorPolicy, x)
using StdExpNursery = corral::BasicNursery<StdExpectedErrorPolicy>;

// later:
std::expected<void, std::error_code> result = WITH_STDEXP_NURSERY(n) {
    n.start([&]() -> corral::Task<std::expected<void, std::error_code>> {
        // ...
        if (somethingBad) { co_return std::unexpected(...); }
    });

    // void-returning tasks can also be submitted
    n.start([&]() -> corral::Task<void> { /*...*/ });

    // ...
    if (somethingElseBad) { co_return std::unexpected(...); }
    co_return corral::join; // as usual
};
```

Such a nursery accepts tasks returning the wrapped type for `void` (here,
`std::expected<void, std::error_code>`). A task returning an error cancels the
remaining tasks in the nursery, and the error becomes the result of the nursery
block, which the calling code should inspect. Tasks returning plain `void` can
also be submitted, and are considered to never fail.

The nursery block itself can `co_return corral::join` or `corral::cancel` as
usual, but can also `co_return` an error, wrapped in the same return type.
Such an error is handled similarly: any other tasks running in the nursery
are cancelled, and the error is returned out of the nursery block.


## Deducing error policies

Instead of having to spell out error policies in each case, corral supports
deducing error policies from the arguments to awaitable combiners (`anyOf()`
etc.). To do this, specialize the `corral::UseErrorPolicy` type trait for the
relevant types:

```cpp
template <class T>
struct corral::UseErrorPolicy<std::expected<T, std::error_code>> {
    using Type = StdExpectedErrorPolicy;
};
```

Now, if an error policy is not specified explicitly for a combiner, it will use
the policy deduced from the arguments, provided they all agree on which policy
to use (mixing policies is a compile-time error).

Additionally, a default error policy may be set up for the whole codebase
through `#define CORRAL_DEFAULT_ERROR_POLICY MyErrorPolicy`.

Corral ships with two error policies out of the box:

  - `corral::UseExceptions`, which assumes C++ exceptions are used for error
    reporting;
  - `corral::Infallible`, which assumes nothing ever fails.

Unless configured otherwise, corral uses `UseExceptions` as the default policy
if C++ exceptions are enabled, and `Infallible` otherwise.


## (Semi-)automatic error propagation

Using values for error propagation usually comes with a lot of boilerplate
code: every call has to be accompanied by an if-block checking
for errors, like

```cpp
corral::Task<std::expected<int, std::error_code>> inner();

corral::Task<std::expected<int, std::error_code>> outer() {
    auto in = co_await inner();
    if (!in) {
        co_return std::unexpected(in.error());
    }

    co_return *in + 1;
}
```

To help reduce such boilerplate, corral provides a helper macro, `CORRAL_CO_TRY`,
which automatically pulls in an applicable error policy (see [above](#deducing-error-policies)).
For a particular codebase it might make sense to alias it to something shorter
(like `co_try`, unless this identifier is already taken for something else):

```cpp
#define co_try CORRAL_CO_TRY

corral::Task<std::expected<int, std::error_code>> outer() {
    int in = co_try co_await inner();
    co_return in + 1;
}
```

Note that `co_try` takes a wrapped value, not an awaitable; an extra `co_await`
might be necessary.
