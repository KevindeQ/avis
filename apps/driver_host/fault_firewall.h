#ifndef AVIS_DRIVER_HOST_FAULT_FIREWALL_H
#define AVIS_DRIVER_HOST_FAULT_FIREWALL_H

// The fault firewall (docs/design/05a-driver-host.md §8): runs a call so that neither a C++ exception nor a structured
// exception (an access violation, a division by zero) leaves it. What a structured exception leaves behind can't be
// trusted: the destructors of the frames it went through don't run. Stack overflow and heap corruption go on to the
// process's crash handler.

#include "avis/error.h"

#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

namespace avis::driver_host
{
    enum class fault_kind : std::uint8_t
    {
        failure, // the call returned an error
        exception, // a C++ exception
        structured // a structured exception
    };

    struct call_fault
    {
        fault_kind kind = fault_kind::failure;
        std::string message;
    };

    namespace detail
    {
        // What the thunk's filter saw
        struct structured_exception
        {
            std::uint32_t code = 0;
            const void* address = nullptr; // of the instruction
            bool has_access = false; // an access violation: what it did where
            std::uint64_t access = 0; // 0: read, 1: write, 8: execute
            std::uint64_t target = 0;
        };

        // fault_firewall_seh.cpp: call(argument), which lets no C++ exception out; false when a structured exception
        // ended it
        bool call_structured(void (*call)(void*), void* argument, structured_exception& seen);

        // "access violation (0xC0000005) reading 0x0 at avis_driver_host.exe+0x1a2b"
        std::string describe(const structured_exception& exception);
    } // namespace detail

    // Runs `call`, which returns a result, through the firewall
    template<typename Call>
    auto run_guarded(Call&& call) -> std::expected<typename std::invoke_result_t<Call>::value_type, call_fault>
    {
        using outcome_type = std::invoke_result_t<Call>;
        struct frame
        {
            std::remove_reference_t<Call>* call = nullptr;
            std::optional<outcome_type> outcome;
            std::exception_ptr exception;
        };
        frame work{ .call = &call };
        detail::structured_exception seen;
        const bool returned = detail::call_structured(
            [](void* const argument)
            {
                frame& in = *static_cast<frame*>(argument);
                try
                {
                    in.outcome.emplace(std::invoke(*in.call));
                }
                catch (...)
                {
                    in.exception = std::current_exception();
                }
            },
            &work,
            seen);
        if (!returned)
        {
            return std::unexpected{ call_fault{ fault_kind::structured, detail::describe(seen) } };
        }
        if (work.exception)
        {
            return std::unexpected{ call_fault{ fault_kind::exception, make_error(work.exception).message } };
        }
        if (!*work.outcome)
        {
            return std::unexpected{ call_fault{ fault_kind::failure, std::move(*work.outcome).error().message } };
        }
        if constexpr (std::is_void_v<typename outcome_type::value_type>)
        {
            return {};
        }
        else
        {
            return std::move(**work.outcome);
        }
    }
} // namespace avis::driver_host

#endif
