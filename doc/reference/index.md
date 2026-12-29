# API reference

## General notes on usage

All names are defined in `namespace corral`, except macros which are
prefixed with `CORRAL_`.

See `corral/config.h` for documentation on the semantics of various
`#define`s that you can provide to customize corral to fit your needs.
Any customization macros that you use must be defined before you include
any corral headers.

All the functionality described here is provided by:
```cpp
#include <corral/corral.h>
```
If you are using the Boost.Asio integration, you should additionally:
```cpp
#include <corral/asio.h>
```

The names, semantics, and availability of anything in `corral::detail::`
are subject to change without notice.  Entities in top-level `corral::` namespace
are considered stable; We will try to avoid backward-incompatible changes to entities
in the top-level `corral::` namespace, and to flag the changes we can't avoid.

The reference is split into the following pages:

* [Core](core.md): `run()`, `Task`, `Nursery`, `UnsafeNursery`,
  `EventLoopTraits`
* [Combiners and wrappers](combiners.md): `anyOf()`, `allOf()`,
  `mostOf()`, `noncancellable()`, `try_()`, `with()`, `CBPortal`,
  and friends
* [Synchronization primitives](sync.md): `Event`, `ParkingLot`,
  `Semaphore`, `Shared`, `Value`, `Channel`
* [Multithreading support](threads.md): `runThreaded()`, `Thread`,
  `ThreadBarrier`, `ThreadPtr`, `CancelToken`, `CpuThreadPool`,
  `ThreadNotification`
* [Introspection and Executor](lowlevel.md)
