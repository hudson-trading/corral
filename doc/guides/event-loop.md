# Integrating an event loop

Since async functions only run when awaited, you need a call to
`corral::run()` to get the async portion of your program off the
ground.  In addition to starting the top-level async function, `run()`
needs to run an event loop that will
serve whatever needs you have for I/O and timeouts. Since corral
strives to be flexible with respect to the specific event loop
implementation you choose, it can accept any type of event loop to
run, but it needs a bit of help defining some basic operations: how to
start and stop it, for example. You can provide this help by
specializing the `corral::EventLoopTraits` class for your specific
event loop type.

For example, if we're running under Qt, whose `QApplication` exposes
`exec()` and `exit()` methods, we can write:

```cpp
namespace corral {
template<>
struct EventLoopTraits<QApplication> {
    static void run(QApplication& app) { app.exec(); }
    static void stop(QApplication& app) { app.exit(); }

    // Only used for asserting against nested run() on the same event
    // loop, which is not supported. It's OK to provide a no-op definition
    // if you promise not to try to do nested run()s.
    static bool isRunning(QApplication& app) noexcept { return false; }

    // Return a value identifying the event loop. This is used to tell whether
    // two executors are running in the same environment or whether one
    // is nested in the other; the latter would occur if you call a
    // synchronous function that secretly uses corral::run() (with its
    // own separate event loop) internally. You can use the address
    // of the event loop object as its ID unless you have a situation where the
    // same underlying event loop can be accessed via multiple objects.
    static EventLoopID eventLoopID(QApplication& app) { return EventLoopID(&app); }
};
}
```

Now we can run async tasks and use the Qt event loop to deliver events
to them:

```cpp
corral::Task<int> asyncMain() {
    // spawn more tasks
    // wait on Qt signals
    // do awesome things
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    return corral::run(app, asyncMain());
}
```

In addition to the `EventLoopTraits`, you will want to define some awaitables
that wrap your event loop's operations, such as performing I/O or waiting
for a timeout or signal. Different event loops are implemented differently
enough in these respects that we can only refer you to your event loop's
documentation; [Writing custom awaitables](custom-awaitables.md)
describes the mechanics. `examples/qt_echo_server.cc` in the source tree
shows a complete Qt integration.

If you intend to employ multiple threads, you will also need to
specialize `corral::ThreadNotification` for your event loop; see
[Multithreading](multithreading.md).
