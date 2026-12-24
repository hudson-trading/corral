# Prerequisites and installation

Corral is a header-only library, so you can just copy the `corral`
subdirectory into your project and start using it. It does not depend
on any external libraries on its own. If you want to build the tests,
you will need Catch2, and the examples require various other I/O libraries.

All of corral's functionality is available through a single header,
[`corral/corral.h`](https://github.com/hudson-trading/corral/blob/master/corral/corral.h).
Note, though, that corral internally `#include`s all its headers
through relative paths and therefore does not assume any particular include
path (or any compiler flags beyond the obvious `-std=c++20`);
`#include "../../third_party/concurrency/corral/corral.h"` would work just fine.

Corral is I/O and event loop agnostic, and needs to be told how to drive
whichever event loop your program uses. To allow people to explore more
easily and quickly get something running, it ships with support for Asio
out of the box; see [Asio support](asio.md). Other I/O frameworks or event
loops can be adapted relatively straightforwardly; see
[Integrating an event loop](../guides/event-loop.md)
(`examples/qt_echo_server.cc` shows bridging of corral and Qt).

Corral's behavior can be tweaked for a particular code base (say, wired
to your preferred `assert()` implementation) by defining a few
corral-specific macros before including any corral header.
See [`corral/config.h`](https://github.com/hudson-trading/corral/blob/master/corral/config.h)
for details.
