// avis::any_sender_of (docs/design/07-io-layer.md §4.1)

#include "avis/any_sender_of.h"
#include "avis/sender_of.h"
#include "avis/threading/parallel_helpers.h"

#include <stdexec/execution.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

using avis::any_sender_of;
using avis::threading::sync_wait_result;

static_assert(avis::sender_of<any_sender_of<std::unique_ptr<int>>, std::unique_ptr<int>>);

namespace
{
    avis::error failure()
    {
        return avis::make_error(avis::generic_error_kind::logic_error, "the failure");
    }

    // A sender that stays pending until it's stopped
    struct until_stopped
    {
        using sender_concept = stdexec::sender_tag;
        using completion_signatures = avis::completions<int>;

        template<typename Receiver>
        struct operation
        {
            using operation_state_concept = stdexec::operation_state_tag;

            struct on_stop
            {
                operation* self;

                void operator()() const noexcept
                {
                    stdexec::set_stopped(std::move(self->receiver));
                }
            };

            void start() & noexcept
            {
                callback.emplace(stdexec::get_stop_token(stdexec::get_env(receiver)), on_stop{ this });
            }

            Receiver receiver;
            std::optional<stdexec::stop_callback_for_t<stdexec::stop_token_of_t<stdexec::env_of_t<Receiver>>, on_stop>>
                callback;
        };

        template<stdexec::receiver Receiver>
        operation<Receiver> connect(Receiver receiver) &&
        {
            return { std::move(receiver), std::nullopt };
        }
    };
} // namespace

TEST_CASE("any_sender_of completes as the sender it erases", "[unit]")
{
    const auto value = sync_wait_result(any_sender_of<std::unique_ptr<int>>{ stdexec::just(std::make_unique<int>(7)) });
    REQUIRE(value);
    CHECK(**value == 7);

    CHECK(sync_wait_result(any_sender_of<>{ stdexec::just() }));

    const auto failed = sync_wait_result(any_sender_of<int>{ stdexec::just_error(failure()) });
    REQUIRE_FALSE(failed);
    CHECK(failed.error().message == "the failure");

    const auto stopped = sync_wait_result(any_sender_of<int>{ stdexec::just_stopped() });
    REQUIRE_FALSE(stopped);
    CHECK(stopped.error().code == static_cast<std::int32_t>(avis::generic_error_kind::cancelled));
}

TEST_CASE("any_sender_of composes, inside and out", "[unit]")
{
    // A pipeline with let_* in it is erased, erased again, and used in another
    any_sender_of<int> inner{ stdexec::just(20) |
                              stdexec::let_value(
                                  [](const int value) -> any_sender_of<int> { return stdexec::just(value + 1); }) |
                              avis::threading::into_internal_error() };
    any_sender_of<std::string> outer{ std::move(inner) | stdexec::then([](const int value) noexcept
                                                                       { return std::string(2, 'a' + value); }) };
    const auto text = sync_wait_result(
        std::move(outer) | stdexec::let_value([](std::string& value) { return stdexec::just(value + "!"); }));
    REQUIRE(text);
    CHECK(*text == "vv!");
}

TEST_CASE("any_sender_of passes a stop request on", "[unit]")
{
    stdexec::inplace_stop_source source;

    SECTION("an inplace_stop_token")
    {
        source.request_stop();
        const auto stopped = sync_wait_result(
            stdexec::write_env(
                any_sender_of<int>{ until_stopped{} }, stdexec::prop{ stdexec::get_stop_token, source.get_token() }));
        REQUIRE_FALSE(stopped);
    }

    SECTION("a token of another type, through when_all's own")
    {
        // just_error stops the erased sender next to it
        const auto failed = sync_wait_result(
            stdexec::when_all(
                any_sender_of<int>{ until_stopped{} }, any_sender_of<int>{ stdexec::just_error(failure()) }));
        REQUIRE_FALSE(failed);
        CHECK(failed.error().message == "the failure");
    }
}
