// This file is part of corral, a lightweight C++20 coroutine library.
//
// Copyright (c) 2024-2025 Hudson River Trading LLC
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

#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <tuple>

#include "../Task.h"
#include "../concepts.h"
#include "../config.h"
#include "Promise.h"
#include "frames.h"
#include "utility.h"

#if defined(_MSC_VER) && __cpp_exceptions
// Exported by vcruntime (used by the STL's own excptptr.cpp); yields the
// thread's slot holding the `EXCEPTION_RECORD*` of the exception currently
// being handled. Declared without `__declspec(dllimport)` so that it links
// against both the DLL and the static CRT.
extern "C" void** __cdecl __current_exception();
#endif

namespace corral::detail {

struct RethrowCurrentException;

class TryBlockBase : public TaskParent<void> {
  protected:
    CORRAL_NO_UNIQUE_ADDR exception_ptr exception_;
    friend RethrowCurrentException;
};

struct Ellipsis {};

#if defined(_MSC_VER) && __cpp_exceptions
// On the MSVC C++ ABI (MSVC proper and clang-cl, but *not* MinGW, which
// uses the Itanium ABI and refcounted exception objects), `exception_ptr`
// owns a private copy of the exception object, and `rethrow_exception()`
// throws yet another, temporary copy that is destroyed as soon as the
// catch clause which bound to it completes. Since catch-handler tasks run
// after the catch clause in TryBlock::dispatchException() has returned,
// passing the reference bound there into the handler would leave it
// dangling. The helpers below recover a reference into the copy owned by
// the exception_ptr instead, which stays alive for as long as the TryBlock
// holds the exception_ptr.
//
// This relies on two layouts frozen by the MSVC ABI:
//   * `std::exception_ptr` is layout-compatible with
//     `std::shared_ptr<const EXCEPTION_RECORD>`, whose first word is the
//     record pointer;
//   * a C++ exception record carries the `EHParameters` from vcruntime's
//     `ehdata.h` in its `ExceptionInformation` array.

/// Mirror of `EXCEPTION_RECORD` (from `<winnt.h>`) for a C++ exception,
/// with `ExceptionInformation` spelled out as the C++ EH parameters.
/// Declared here to avoid dragging `<windows.h>` into a public header.
struct MsvcEhRecord {
    static constexpr unsigned long CxxExceptionCode = 0xE06D7363; // 'msc'
    static constexpr std::uintptr_t CxxMagicNumber = 0x19930520;

    unsigned long exceptionCode;
    unsigned long exceptionFlags;
    const MsvcEhRecord* nestedRecord;
    const void* exceptionAddress;
    unsigned long numberParameters;

    // ExceptionInformation[0]: EH_MAGIC_NUMBER1, identifies the C++ EH
    // parameter layout that follows.
    std::uintptr_t magic;
    // ExceptionInformation[1]: the (most-derived) exception object.
    void* exceptionObject;
    // ExceptionInformation[2]: the compiler-generated `_ThrowInfo` for
    // the thrown type (destructor, list of catchable base types, etc.).
    // Exactly one of those exists per thrown type, so pointer equality
    // identifies the thrown type.
    const void* throwInfo;
    // ExceptionInformation[3] (64-bit only) is the image base used to
    // resolve RVAs in `throwInfo`; not needed here.

    bool isCxxException() const noexcept {
        return exceptionCode == CxxExceptionCode && magic == CxxMagicNumber;
    }

    /// The record for the exception currently being handled.
    static const MsvcEhRecord* current() noexcept {
        return *reinterpret_cast<MsvcEhRecord**>(::__current_exception());
    }

    /// The record stored inside an exception_ptr.
    static const MsvcEhRecord* storedIn(const std::exception_ptr& p) noexcept {
        return *reinterpret_cast<const MsvcEhRecord* const*>(&p);
    }
};

/// Given a reference bound by a catch clause to the temporary thrown by
/// `rethrow_exception(p)`, returns a reference to the same subobject
/// inside the copy owned by `p`.
///
/// Both copies were copy-constructed from the same most-derived object,
/// so they share layout, vtables and vbtables; hence the displacement the
/// compiler applied to produce `caught` (base class adjustment, if any)
/// is valid for the owned copy as well.
template <class T>
T& retainCaughtException(const std::exception_ptr& p, T& caught) noexcept {
    const MsvcEhRecord* live = MsvcEhRecord::current();
    const MsvcEhRecord* stored = MsvcEhRecord::storedIn(p);
    if (!live || !stored || !live->isCxxException() ||
        !stored->isCxxException() || live->throwInfo != stored->throwInfo) {
        // The exception being handled is not a rethrow of `p`, or the ABI
        // differs from what we expect; continuing would hand out a dangling
        // reference, so bail out loudly instead.
        std::terminate();
    }
    const char* caughtAddr =
            reinterpret_cast<const char*>(std::addressof(caught));
    const std::ptrdiff_t offset =
            caughtAddr - static_cast<const char*>(live->exceptionObject);
    return *reinterpret_cast<T*>(static_cast<char*>(stored->exceptionObject) +
                                 offset);
}
#endif

#if defined(__clang__) && __clang_major__ < 19
// See TryBlock::continuation() below for details.
#define CORRAL_DEFER_TASK_DESTRUCTION 1

// ProxyFrame is noncopyable, but TryBlock needs to stay movable.
struct MaybeTryBlockTrampoline : ProxyFrame {
    MaybeTryBlockTrampoline() = default;
    MaybeTryBlockTrampoline(MaybeTryBlockTrampoline&&) noexcept
      : ProxyFrame() {}
};
#else
struct MaybeTryBlockTrampoline {};
#endif


template <class Try, class Finally, class... Catch>
class TryBlock final : public TryBlockBase,
                       private MaybeTryBlockTrampoline,
                       public YieldsLikeAwaitTag {
    enum class Stage { TRY, CATCH, FINALLY };

  public:
    TryBlock(Try try_, Finally finally, std::tuple<Catch...> catch_)
      : catchLambdas_(std::move(catch_)),
        finallyLambda_(std::forward<Finally>(finally)) {
        new (&tryLambda_) Try(std::forward<Try>(try_));
    }

    TryBlock(TryBlock&&) = default;

    ~TryBlock() { CORRAL_ASSERT(!task_); }

    void await_set_executor(Executor* ex) noexcept { executor_ = ex; }
    bool await_ready() const noexcept { return false; }

    bool await_early_cancel() noexcept {
        earlyCancel_ = true;
        return false;
    }

    Handle await_suspend(Handle h) {
        parent_ = h;
        Handle ret = invoke(tryLambda_);
        if (stage_ != Stage::FINALLY && task_ && earlyCancel_) {
            task_->cancel();
        }
        return ret;
    }

    bool await_cancel(Handle) noexcept {
        if (stage_ != Stage::FINALLY && task_) {
            task_->cancel();
        } else {
            // Finally-block is not cancellable and must run to completion
        }
        return false;
    }

    bool await_must_resume() const noexcept {
        return completed_ || (exception_ && !exceptionHandled_);
    }

    void await_resume() {
        if (exception_ && !exceptionHandled_) {
            rethrow_exception(exception_);
        }
    }

    void await_introspect(detail::TaskTreeCollector& c) const noexcept {
        if (task_) {
            task_->await_introspect(c);
        }
    }

  private:
    template <class Lambda, class... Args>
    Handle invoke(const Lambda& lambda, Args&&... args) {
        if constexpr (std::is_same_v<Lambda, Void>) {
            CORRAL_TRACE("   ...try-block %p, (%s; no-op)", this,
                         stageName(stage_));
            storeValue(Void{});
            return continuation(nullptr);
        } else {
#if __cpp_exceptions
            try {
#endif
                auto task = lambda(std::forward<Args>(args)...);
                if (task.ready()) {
                    storeValue(std::move(task).takeValue());
                    return continuation(nullptr);
                } else {
                    task_.reset(task.release());
                    CORRAL_TRACE("   ...try-block %p (%s; pr = %p)", this,
                                 stageName(stage_), task_.get());
                    task_->setExecutor(executor_);
                    return task_->start(this, parent_);
                }
#if __cpp_exceptions
            } catch (...) {
                CORRAL_TRACE("   ...try-block %p, (%s; early-failed)", this,
                             stageName(stage_));
                storeException();
                return continuation(nullptr);
            }
#endif
        }
    }

    void storeValue(Void) override {
        if (stage_ == Stage::TRY || stage_ == Stage::CATCH) {
            completed_ = true;
            exception_ = exception_ptr{};
        }
    }

    void storeException() noexcept override {
        if (stage_ == Stage::FINALLY && exception_) {
            std::terminate(); // multiple exceptions in flight
        } else {
            exception_ = current_exception();
            exceptionHandled_ = false;
        }
    }

    Handle continuation(BasePromise* p) noexcept override {
        CORRAL_ASSERT(p == task_.get());
#ifdef CORRAL_DEFER_TASK_DESTRUCTION
        // clang 18 and earlier may hit a use-after-free when destroying a task
        // from within its own await_suspend(), so we construct a trampoline,
        // return it through symmetric transfer, and *then* proceed with
        // destruction of the task and advance to the next stage.
        this->resumeFn = +[](CoroutineFrame* frame) {
            auto self = static_cast<TryBlock*>(frame);
            self->proceed().resume();
        };
        return this->toHandle();
#else
        return proceed();
#endif
    }

    Handle proceed() noexcept {
        CORRAL_TRACE("Try-block %p (stage %s) %s, %s.", this, stageName(stage_),
                     exception_ ? "raised an exception" : "exited normally",
                     stage_ != Stage::FINALLY ? "continuing with.."
                                              : "resuming parent");

        task_.reset();

        if (stage_ == Stage::TRY) {
            tryLambda_.~Try();
            if (exception_) {
                stage_ = Stage::CATCH;
                return dispatchException();
            }
            stage_ = Stage::FINALLY;
            return invoke(finallyLambda_);

        } else if (stage_ == Stage::CATCH) {
            stage_ = Stage::FINALLY;
            return invoke(finallyLambda_);

        } else if (stage_ == Stage::FINALLY) {
            return std::exchange(parent_, noopHandle());

        } else {
            CORRAL_ASSERT_UNREACHABLE();
        }
    }

    template <size_t I = 0> Handle dispatchException() {
#if __cpp_exceptions
        if constexpr (I == sizeof...(Catch)) {
            return continuation(nullptr);
        } else {
            using Handler = std::tuple_element_t<I, std::tuple<Catch...>>;
            using Exception =
                    typename CallableSignature<Handler>::template Arg<0>;
            if constexpr (std::is_same_v<Exception, Ellipsis>) {
                return invoke(std::get<I>(catchLambdas_), Ellipsis{});
            } else {
                try {
                    std::rethrow_exception(exception_);
                } catch (Exception ex) {
                    exceptionHandled_ = true;
#if defined(_MSC_VER) && __cpp_exceptions
                    if constexpr (std::is_reference_v<Exception>) {
                        return invoke(std::get<I>(catchLambdas_),
                                      retainCaughtException(exception_, ex));
                    } else
#endif
                    {
                        return invoke(std::get<I>(catchLambdas_),
                                      std::forward<Exception>(ex));
                    }
                } catch (...) { return dispatchException<I + 1>(); }
            }
        }
#else
        unreachable();
#endif
    }

    static const char* stageName(Stage s) {
        if (s == Stage::TRY) {
            return "try";
        } else if (s == Stage::CATCH) {
            return "catch";
        } else if (s == Stage::FINALLY) {
            return "finally";
        } else {
            return "unknown";
        }
    }

  private:
    Stage stage_ = Stage::TRY;
    bool earlyCancel_ = false;
    bool completed_ = false;
    bool exceptionHandled_ = false;
    PromisePtr<void> task_;

    union {
        // In scope iff stage_ == Stage::TRY
        CORRAL_NO_UNIQUE_ADDR Try tryLambda_;
    };
    CORRAL_NO_UNIQUE_ADDR std::tuple<Catch...> catchLambdas_;
    CORRAL_NO_UNIQUE_ADDR Finally finallyLambda_;

    Handle parent_;
    Executor* executor_ = nullptr;
};

/// A factory for creating a `try-finally` block through
/// `co_await corral::try_(...).finally(...)` syntax.
template <class Try, class... Catch> class TryBlockBuilder {
    CORRAL_NO_UNIQUE_ADDR Try m_try;
    CORRAL_NO_UNIQUE_ADDR std::tuple<Catch...> m_catch;

  public:
    explicit TryBlockBuilder(Try&& t, std::tuple<Catch...> c)
      : m_try(std::forward<Try>(t)), m_catch(std::move(c)) {}

#if __cpp_exceptions
    template <class C> auto catch_(C&& c) {
        using Sig = CallableSignature<C>;
        static_assert(Sig::Arity == 1 &&
                              std::is_same_v<typename Sig::Ret, Task<void>>,
                      "catch_() argument lambda must conform to "
                      "`Task<void>(const Ex&)` or `Task<void>(Ellipsis)`");
        return TryBlockBuilder<Try, Catch..., C>(
                std::forward<Try>(m_try),
                std::tuple_cat(std::move(m_catch),
                               std::forward_as_tuple(std::forward<C>(c))));
    }
#endif

    template <class Finally>
        requires(std::is_invocable_r_v<Task<void>, Finally>)
    auto finally(Finally&& finally) {
        return TryBlock<Try, Finally, Catch...>(std::forward<Try>(m_try),
                                                std::forward<Finally>(finally),
                                                std::move(m_catch));
    }

    corral::Awaiter<void> auto operator co_await() {
        static_assert(sizeof...(Catch) != 0,
                      "Try-block without any catch- or finally-block?");
        return TryBlock<Try, Void, Catch...>(std::forward<Try>(m_try), Void{},
                                             std::move(m_catch));
    }
};

/// A factory for creating a `try-catch-finally` block through
/// `CORRAL_TRY { ... } CORRAL_CATCH(Ex&) { ... }  CORRAL_FINALLY { ... };`
/// syntax.
class TryBlockMacroFactory {
    template <class Try, class... Catch>
    class Builder : public YieldsLikeAwaitTag {
        Try try_;
        std::tuple<Catch...> catch_;

      public:
        Builder(Try t, std::tuple<Catch...> c)
          : try_(std::forward<Try>(t)), catch_(std::move(c)) {}

#if __cpp_exceptions
        template <class C> auto operator/(C&& c) {
            using Sig = CallableSignature<C>;
            static_assert(Sig::Arity == 1 &&
                                  std::is_same_v<typename Sig::Ret, Task<void>>,
                          "CORRAL_CATCH() argument must be a single exception "
                          "type or `corral::Ellipsis`");

            return Builder<Try, Catch..., C>(
                    std::forward<Try>(try_),
                    std::tuple_cat(std::move(catch_),
                                   std::forward_as_tuple(std::forward<C>(c))));
        }
#endif

        template <class Finally>
            requires(std::is_invocable_r_v<Task<void>, Finally>)
        auto operator%(Finally&& finally) {
            return TryBlock<Try, Finally, Catch...>(
                    std::forward<Try>(try_), std::forward<Finally>(finally),
                    std::move(catch_));
        }

        corral::Awaiter<void> auto operator co_await() {
            static_assert(sizeof...(Catch) != 0,
                          "Try-block without any catch- or finally-block?");
            return TryBlock<Try, Void, Catch...>(std::forward<Try>(try_),
                                                 Void{}, std::move(catch_));
        }
    };

  public:
    template <class Try>
        requires(std::is_invocable_r_v<Task<void>, Try>)
    auto operator%(Try&& try_) {
        return Builder<Try>(std::forward<Try>(try_), std::make_tuple());
    }
};

#if __cpp_exceptions
struct RethrowCurrentException {
    bool await_ready() const noexcept { return false; }
    bool await_early_cancel() noexcept { return false; }
    bool await_must_resume() const noexcept { return true; }

    bool await_suspend(Handle h) {
        auto f = CoroutineFrame::fromHandle(h);
        while (f) {
            if (TaskFrame* task = frameCast<TaskFrame>(f)) {
                BasePromise* p = static_cast<BasePromise*>(task);
                auto parent = dynamic_cast<TryBlockBase*>(p->parent_);
                if (parent && parent->exception_) {
                    exception_ = parent->exception_;
                    break;
                }
            }

            if (ProxyFrame* proxy = detail::frameCast<ProxyFrame>(f)) {
                f = CoroutineFrame::fromHandle(proxy->followLink());
            } else {
                std::terminate();
            }
        }
        return false;
    }

    void await_resume() { rethrow_exception(exception_); }

  private:
    exception_ptr exception_;
};
#endif

} // namespace corral::detail
