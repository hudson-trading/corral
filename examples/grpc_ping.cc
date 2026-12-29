// This file is part of corral, a lightweight C++20 coroutine library.
//
// Copyright (c) 2024-2026 Hudson River Trading LLC
// <opensource@hudson-trading.com>
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//
// SPDX-License-Identifier: MIT

/// An example wiring gRPC (which liberally uses threads internally) to corral.
/// Repeatedly uses `grpc.health.v1.Health` service to ping a gRPC server
/// once per second, and prints the result.

#define GRPC_CALLBACK_API_NONEXPERIMENTAL // enable callback API
                                          // for older libgrpc++

#include <chrono>
#include <concepts>
#include <coroutine>
#include <csignal>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <grpcpp/generic/generic_stub.h> // don't pull in proto definitions
#include <grpcpp/grpcpp.h>
#include <grpcpp/support/client_callback.h>

#include "../corral/asio.h"
#include "../corral/corral.h"

using namespace std::chrono_literals;


template <class Fn>
concept GrpcPrepareUnaryCall =
        std::invocable<Fn, grpc::ClientContext*, grpc::ClientUnaryReactor*>;

/// Wraps the async gRPC callback API into a coroutine awaitable.
///
/// The underlying API is straightforward: the initiation function provided
/// by the client stub takes a completion callback, which is invoked when
/// the call completes; so all we need to do here is to store the coroutine
/// handle and resume() it from the callback.
///
/// Two quirks though:
///   - the callback will be called from a thread spawned by gRPC internally,
///     so we need to ship it back to the thread where the call happened.
///     `corral::ThreadSafeHandle` takes care of this.
///
///   - The recommended callback API takes the callback as a `std::function`,
///     which trades API convenience for (possibly) an extra heap allocation.
///     However, this awaitable is going to get allocated in a coroutine frame,
///     so its lifetime would be managed by C++, so we can employ
///     ClientUnaryReactor instead.
template <GrpcPrepareUnaryCall PrepareFn>
class GrpcUnaryAwaiter : private grpc::ClientUnaryReactor {
    PrepareFn prepare_;
    corral::ThreadSafeHandle handle_;
    grpc::ClientContext ctx_;
    grpc::Status status_;

  public:
    explicit GrpcUnaryAwaiter(PrepareFn prepare)
      : prepare_(std::move(prepare)) {}

    /// We initiate the RPC from `await_suspend()`, so we're never early-ready.
    bool await_ready() const noexcept { return false; }

    void await_suspend(std::coroutine_handle<> h) {
        handle_ = h;
        prepare_(&ctx_, this);
        this->grpc::ClientUnaryReactor::StartCall();

        // Contrary to what https://grpc.io/blog/deadlines/ says, do *not* set
        // a deadline ourselves. Instead, utilize cancellability of GrpcAwaiter,
        // and let the caller cancel us when it runs out of patience.
    }

    grpc::Status await_resume() && noexcept { return std::move(status_); }

    bool await_cancel(std::coroutine_handle<>) noexcept {
        ctx_.TryCancel();
        // TryCancel arranges the completion to get called soon, carrying
        // (hopefully) a CANCELLED status. The callback will `resume()` the
        // parent, so return false here to indicate asynchronous flavor of
        // cancellation.
        return false;
    }

    bool await_must_resume() const noexcept {
        return status_.error_code() != grpc::StatusCode::CANCELLED;
    }

  private:
    // Implements grpc::ClientUnaryReactor
    // Note: this may be called from any thread.
    void OnDone(const grpc::Status& status) override {
        // We don't need any synchronization for `status_`;
        // ThreadSafeHandle will synchronize things for us.
        status_ = status;
        std::move(handle_).resume();
        // `this` may be destroyed by now
    }
};

/// Wraps `GrpcUnaryAwaiter` into an awaitable, so it won't require movability
/// -- see
/// https://hudson-trading.github.io/corral/guides/custom-awaitables/#movability-of-awaitables
template <GrpcPrepareUnaryCall PrepareFn>
corral::Awaitable<grpc::Status> auto grpcUnaryCall(PrepareFn fn) {
    return corral::makeAwaitable<GrpcUnaryAwaiter<PrepareFn>>(std::move(fn));
}

/// protoc emits multiple overloaded stub functions (one taking a properly typed
/// request and response objects, and another taking `grpc::ByteBuffer`),
/// as if deliberately to prevent people from taking addresses of them
/// and have something to pass around to identify gRPC methods.
/// So wrap this to a macro to work around this.
///
/// Now we can use async gRPC interface as easily as regular synchronous calls:
///
///    AddRequest req = /*...*/;
///    AddResponse resp;
///
///    // Sync calls:
///    grpc::ClientContext ctx;
///    grpc::Status st = stub.Add(&ctx, req, &resp);
///
///    // Async calls:
///    grpc::Status st = co_await GRPC_UNARY_CALL(stub.async()->Add,
///                                               &req, &resp);
///
/// Note that `req` and `resp` must stay alive until the call completes
/// (which is naturally the case if they are locals of the awaiting coroutine).
#define GRPC_UNARY_CALL(fn, ...)                                               \
    grpcUnaryCall(                                                             \
            [&](grpc::ClientContext* ctx, grpc::ClientUnaryReactor* reactor) { \
                fn(ctx, __VA_ARGS__, reactor);                                 \
            })


//
// Now put this to use
//

enum class ServingStatus { UNKNOWN = 0, SERVING, NOT_SERVING, SERVICE_UNKNOWN };

/// A makeshift parser for
/// `message HealthCheckResponse { ServingStatus status = 1; }`.
ServingStatus parseServingStatus(const grpc::ByteBuffer& buf) {
    std::vector<grpc::Slice> slices;
    if (grpc::Status st = buf.Dump(&slices); !st.ok()) {
        throw std::runtime_error(st.error_message());
    }
    std::string payload;
    for (const grpc::Slice& slice : slices) {
        payload.append(reinterpret_cast<const char*>(slice.begin()),
                       slice.size());
    }

    if (payload.empty()) {
        return ServingStatus::UNKNOWN;
    } else if (payload.size() >= 2 && payload[0] == 0x08) {
        return static_cast<ServingStatus>(payload[1]);
    } else {
        throw std::runtime_error("unexpected response payload");
    }
}

/// Makes a single call to `grpc.health.v1.Health/Check` and returns the status.
///
/// Uses GenericStub and ByteBuffer to avoid pulling in .proto's --
/// this API is simple enough to serialize and parse by hand.
corral::Task<ServingStatus> pingOnce(boost::asio::io_context& io,
                                     const std::string& url) {
    // This connects lazily (and reconnects as needed), so no need
    // for async or timeout here.
    grpc::GenericStub stub(
            grpc::CreateChannel(url, grpc::InsecureChannelCredentials()));

    // HealthCheckRequest{service: ""} serializes to zero bytes
    // (but the buffer must still be valid, so it cannot be default-constructed)
    grpc::Slice empty;
    grpc::ByteBuffer req(&empty, 1);
    grpc::ByteBuffer resp;

    grpc::Status st = co_await GRPC_UNARY_CALL(
            stub.PrepareUnaryCall, "/grpc.health.v1.Health/Check",
            grpc::StubOptions(), &req, &resp);

    if (!st.ok()) {
        throw std::runtime_error(st.error_message());
    }
    co_return parseServingStatus(resp);
}

corral::Task<void> ping(boost::asio::io_context& io, const std::string& url) {
    while (true) {
        try {
            auto [res, _] = co_await corral::anyOf(pingOnce(io, url),
                                                   corral::sleepFor(io, 1s));

            if (!res) {
                std::cout << url << ": TIMEOUT" << std::endl;
            } else if (res == ServingStatus::SERVING) {
                std::cout << url << ": SERVING" << std::endl;
            } else if (res == ServingStatus::NOT_SERVING) {
                std::cout << url << ": NOT_SERVING" << std::endl;
            } else {
                std::cout << url << ": UNKNOWN" << std::endl;
            }
        } catch (const std::exception& e) {
            std::cout << url << ": " << e.what() << std::endl;
        }

        co_await corral::sleepFor(io, 1s);
    }
}

int main(int argc, char** argv) {
    try {
        if (argc != 2) {
            throw std::runtime_error("usage: grpc_ping <host:port>");
        }
        boost::asio::io_context io(1);
        boost::asio::signal_set signals(io, SIGINT, SIGTERM);
        corral::runThreaded(io, [&]() -> corral::Task<> {
            co_await corral::anyOf(ping(io, argv[1]),
                                   signals.async_wait(corral::asio_awaitable));
        });
    } catch (const std::exception& e) {
        std::cerr << "grpc_ping: " << e.what() << "\n";
        return 1;
    }
}
