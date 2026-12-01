// Tests for queryables and session::query (docs/tasks/13-network.md §13.4): round trips, bulk replies, timeouts,
// held and dropped queries, stop requests and concurrent queries, over loopback sessions

#include "helpers/network_sessions.h"
#include "helpers/runtime_fixture.h"

#include "avis/io/io_context.h"
#include "avis/network/error.h"
#include "avis/network/query.h"
#include "avis/network/queryable.h"
#include "avis/network/session.h"
#include "avis/runtime.h"
#include "avis/sender_of.h"
#include "avis/threading/parallel_helpers.h"

#include <stdexec/execution.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

using avis::network::incoming_query;
using avis::network::message_buffer;
using avis::network::network_error_kind;
using avis::threading::sync_wait_result;
using namespace std::chrono_literals;

static_assert(avis::sender_of<avis::network::query_sender, message_buffer>);

namespace
{
    // size bytes where byte i is (i * 31 + seed) mod 251
    message_buffer pattern(const std::size_t size, const std::uint8_t seed = 0)
    {
        message_buffer buffer{ size };
        for (std::size_t index = 0; index < size; ++index)
        {
            buffer.data()[index] = static_cast<std::byte>((index * 31 + seed) % 251);
        }
        return buffer;
    }

    bool matches_pattern(const std::span<const std::byte> bytes, const std::size_t size, const std::uint8_t seed = 0)
    {
        if (bytes.size() != size)
        {
            return false;
        }
        for (std::size_t index = 0; index < size; ++index)
        {
            if (bytes[index] != static_cast<std::byte>((index * 31 + seed) % 251))
            {
                return false;
            }
        }
        return true;
    }

    message_buffer text(const std::string_view value)
    {
        return message_buffer::copy_of(std::as_bytes(std::span{ value.data(), value.size() }));
    }

    std::string as_text(const std::span<const std::byte> bytes)
    {
        return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    // The outcome of one started query, filled on whichever thread completes it
    struct query_outcome
    {
        std::mutex mutex;
        std::condition_variable completed;
        std::optional<message_buffer> value;
        std::optional<avis::error> error;
        int completions = 0;
        int stops = 0;
        bool on_io_thread = false;

        // Waits for the completion; false after timeout
        bool wait(const std::chrono::milliseconds timeout = 10s)
        {
            std::unique_lock lock{ mutex };
            return completed.wait_for(lock, timeout, [&] { return completions > 0; });
        }

        void record(std::optional<message_buffer> value_in, std::optional<avis::error> error_in, const bool stopped)
        {
            {
                const std::scoped_lock lock{ mutex };
                on_io_thread = avis::io::io_context::current() == &avis::runtime::io_context();
                value = std::move(value_in);
                error = std::move(error_in);
                stops += stopped ? 1 : 0;
                ++completions;
            }
            completed.notify_all();
        }
    };

    struct query_receiver
    {
        using receiver_concept = stdexec::receiver_tag;

        void set_value(message_buffer reply) noexcept
        {
            outcome->record(std::move(reply), std::nullopt, false);
        }

        void set_error(avis::error error) noexcept
        {
            outcome->record(std::nullopt, std::move(error), false);
        }

        void set_stopped() noexcept
        {
            outcome->record(std::nullopt, std::nullopt, true);
        }

        auto get_env() const noexcept
        {
            return stdexec::prop{ stdexec::get_stop_token, token };
        }

        query_outcome* outcome;
        stdexec::inplace_stop_token token;
    };

    // Fails with the error's message when the query didn't complete with a value
    void require_value(const query_outcome& outcome)
    {
        if (outcome.error)
        {
            FAIL(outcome.error->message);
        }
        REQUIRE(outcome.value);
    }

    template<typename Result>
    void require_reply(const Result& reply)
    {
        if (!reply)
        {
            FAIL(reply.error().message);
        }
    }

    // A connected and started query with its outcome and stop source. Not movable.
    class started_query
    {
    public:
        explicit started_query(avis::network::query_sender sender) :
            operation_{ stdexec::connect(std::move(sender), query_receiver{ &outcome, source.get_token() }) }
        {
            stdexec::start(operation_);
        }

        query_outcome outcome;
        stdexec::inplace_stop_source source;

    private:
        stdexec::connect_result_t<avis::network::query_sender, query_receiver> operation_;
    };

    // Queries held by a queryable, answered later from the test
    struct held_queries
    {
        std::mutex mutex;
        std::condition_variable arrived;
        std::vector<incoming_query> queries;

        void add(incoming_query query)
        {
            {
                const std::scoped_lock lock{ mutex };
                queries.push_back(std::move(query));
            }
            arrived.notify_all();
        }

        // Waits for count queries and takes them; fewer when they don't come within 10 s. Safe from any thread.
        std::vector<incoming_query> take(const std::size_t count)
        {
            std::unique_lock lock{ mutex };
            arrived.wait_for(lock, 10s, [&] { return queries.size() >= count; });
            return std::exchange(queries, {});
        }
    };

    constexpr auto echo_key = "avis/test/query/echo";
} // namespace

TEST_CASE_METHOD(avis::tests::runtime_fixture, "network query round trips a request and a bulk reply", "[network]")
{
    auto pair = avis::tests::connected_sessions();

    auto echo = pair.first.declare_queryable(
        echo_key,
        [](incoming_query query)
        {
            if (query.payload().size() == 1 && query.payload()[0] == std::byte{ 0xB })
            {
                (void)query.reply(pattern(32u << 20, 7));
                return;
            }
            (void)query.reply(message_buffer::copy_of(query.payload()));
        });
    REQUIRE(echo);
    avis::tests::wait_until_declarations_arrive(pair.first, pair.second);
    CHECK(echo->is_declared());
    CHECK(echo->key() == echo_key);

    SECTION("a 1 MiB request comes back as a 1 MiB reply")
    {
        auto reply = sync_wait_result(pair.second.query(echo_key, pattern(1u << 20, 3), 10s));
        require_reply(reply);
        CHECK(matches_pattern(reply->span(), 1u << 20, 3));
    }

    SECTION("a 32 MiB bulk reply arrives intact")
    {
        message_buffer marker{ 1 };
        marker.data()[0] = std::byte{ 0xB };
        auto reply = sync_wait_result(pair.second.query(echo_key, std::move(marker), 20s));
        require_reply(reply);
        CHECK(matches_pattern(reply->span(), 32u << 20, 7));
    }

    SECTION("an empty request gets an empty reply")
    {
        auto reply = sync_wait_result(pair.second.query(echo_key, message_buffer{}, 10s));
        require_reply(reply);
        CHECK(reply->empty());
    }

    SECTION("the completion runs on the IO context")
    {
        started_query query{ pair.second.query(echo_key, text("where"), 10s) };
        REQUIRE(query.outcome.wait());
        CHECK(query.outcome.on_io_thread);
        require_value(query.outcome);
        CHECK(as_text(query.outcome.value->span()) == "where");
    }
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture, "network query reports timeouts, error replies and no reply", "[network]")
{
    auto pair = avis::tests::connected_sessions();
    held_queries held;

    SECTION("a queryable that never replies times out within 20% of the timeout")
    {
        auto silent = pair.first.declare_queryable(echo_key, [&](incoming_query query) { held.add(std::move(query)); });
        REQUIRE(silent);
        avis::tests::wait_until_declarations_arrive(pair.first, pair.second);

        constexpr auto timeout = 500ms;
        const auto begin = std::chrono::steady_clock::now();
        auto reply = sync_wait_result(pair.second.query(echo_key, text("anyone?"), timeout));
        const auto elapsed = std::chrono::steady_clock::now() - begin;

        REQUIRE_FALSE(reply);
        CHECK(avis::network::is_error(reply.error(), network_error_kind::query_timeout));
        CHECK(elapsed >= timeout);
        CHECK(elapsed <= timeout * 1.2);
        CHECK(held.take(1).size() == 1);
    }

    SECTION("a query dropped unanswered gives no_reply")
    {
        auto dropping = pair.first.declare_queryable(echo_key, [](incoming_query) {});
        REQUIRE(dropping);
        avis::tests::wait_until_declarations_arrive(pair.first, pair.second);

        auto reply = sync_wait_result(pair.second.query(echo_key, text("hello"), 5s));
        REQUIRE_FALSE(reply);
        CHECK(avis::network::is_error(reply.error(), network_error_kind::no_reply));
    }

    SECTION("a key nobody answers gives no_reply")
    {
        auto reply = sync_wait_result(pair.second.query("avis/test/query/nobody", text("hello"), 5s));
        REQUIRE_FALSE(reply);
        CHECK(avis::network::is_error(reply.error(), network_error_kind::no_reply));
    }

    SECTION("an error reply is query_failed with its text")
    {
        auto failing = pair.first.declare_queryable(
            echo_key, [](incoming_query query) { (void)query.reply_error(text("busy elsewhere")); });
        REQUIRE(failing);
        avis::tests::wait_until_declarations_arrive(pair.first, pair.second);

        auto reply = sync_wait_result(pair.second.query(echo_key, text("connect"), 5s));
        REQUIRE_FALSE(reply);
        CHECK(avis::network::is_error(reply.error(), network_error_kind::query_failed));
        CHECK(reply.error().message.find("busy elsewhere") != std::string::npos);
    }

    SECTION("a handler that throws drops the query")
    {
        auto throwing = pair.first.declare_queryable(
            echo_key, [](incoming_query) { throw std::runtime_error{ "handler failure" }; });
        REQUIRE(throwing);
        avis::tests::wait_until_declarations_arrive(pair.first, pair.second);

        auto reply = sync_wait_result(pair.second.query(echo_key, text("hello"), 5s));
        REQUIRE_FALSE(reply);
        CHECK(avis::network::is_error(reply.error(), network_error_kind::no_reply));
    }
}

TEST_CASE_METHOD(avis::tests::runtime_fixture, "network held queries are answered later", "[network]")
{
    auto pair = avis::tests::connected_sessions();
    held_queries held;
    auto holding = pair.first.declare_queryable(echo_key, [&](incoming_query query) { held.add(std::move(query)); });
    REQUIRE(holding);
    avis::tests::wait_until_declarations_arrive(pair.first, pair.second);

    SECTION("a query answered from another thread 500 ms later completes the sender")
    {
        started_query query{ pair.second.query(echo_key, text("step 4"), 10s) };

        // Catch2 assertions stay on the test thread: the service thread only records
        std::string held_key;
        bool replied = false;
        std::thread service{ [&]
                             {
                                 auto queries = held.take(1);
                                 if (queries.empty())
                                 {
                                     return;
                                 }
                                 std::this_thread::sleep_for(500ms);
                                 held_key = queries[0].key();
                                 const std::string request = as_text(queries[0].payload());
                                 replied = queries[0].reply(text(request + " done")).has_value();
                             } };

        const auto begin = std::chrono::steady_clock::now();
        REQUIRE(query.outcome.wait());
        const auto elapsed = std::chrono::steady_clock::now() - begin;
        service.join();

        CHECK(held_key == echo_key);
        CHECK(replied);
        require_value(query.outcome);
        CHECK(as_text(query.outcome.value->span()) == "step 4 done");
        CHECK(elapsed >= 450ms);
        CHECK(query.outcome.on_io_thread);
    }

    SECTION("a held query dropped later gives no_reply")
    {
        started_query query{ pair.second.query(echo_key, text("hello"), 10s) };
        {
            auto queries = held.take(1);
            CHECK_FALSE(query.outcome.wait(100ms));
        }
        REQUIRE(query.outcome.wait());
        REQUIRE(query.outcome.error);
        CHECK(avis::network::is_error(*query.outcome.error, network_error_kind::no_reply));
    }

    SECTION("a moved query stays answerable and the moved-from one is empty")
    {
        started_query query{ pair.second.query(echo_key, text("move me"), 10s) };
        auto queries = held.take(1);
        REQUIRE(queries.size() == 1);
        incoming_query moved = std::move(queries[0]);
        CHECK_FALSE(queries[0].is_valid());
        CHECK(queries[0].key().empty());
        CHECK(queries[0].payload().empty());
        CHECK_FALSE(queries[0].reply(text("nothing")));
        CHECK(moved.is_valid());
        CHECK(moved.reply(text("moved")));

        // The reply arrives while the query is still held: it isn't waiting for the query's end
        REQUIRE(query.outcome.wait());
        require_value(query.outcome);
        CHECK(as_text(query.outcome.value->span()) == "moved");
    }
}

TEST_CASE_METHOD(avis::tests::runtime_fixture, "network query stops on request", "[network]")
{
    auto pair = avis::tests::connected_sessions();
    held_queries held;
    auto holding = pair.first.declare_queryable(echo_key, [&](incoming_query query) { held.add(std::move(query)); });
    REQUIRE(holding);
    avis::tests::wait_until_declarations_arrive(pair.first, pair.second);

    SECTION("a stop request completes with set_stopped, and a reply afterwards does nothing")
    {
        started_query query{ pair.second.query(echo_key, text("hello"), 10s) };
        auto queries = held.take(1);
        REQUIRE(queries.size() == 1);

        query.source.request_stop();
        REQUIRE(query.outcome.wait());
        CHECK(query.outcome.stops == 1);
        CHECK(query.outcome.on_io_thread);

        // The late reply may be refused by Zenoh (the get is cancelled) or ignored; either way nothing completes
        (void)queries[0].reply(text("too late"));
        std::this_thread::sleep_for(200ms);
        const std::scoped_lock lock{ query.outcome.mutex };
        CHECK(query.outcome.completions == 1);
        CHECK_FALSE(query.outcome.value);
    }

    SECTION("a stop requested before start completes with set_stopped and sends nothing")
    {
        query_outcome outcome;
        stdexec::inplace_stop_source source;
        source.request_stop();
        auto operation = stdexec::connect(
            pair.second.query(echo_key, text("hello"), 10s), query_receiver{ &outcome, source.get_token() });
        stdexec::start(operation);
        REQUIRE(outcome.wait());
        CHECK(outcome.stops == 1);

        std::this_thread::sleep_for(200ms);
        const std::scoped_lock lock{ held.mutex };
        CHECK(held.queries.empty());
    }
}

TEST_CASE_METHOD(avis::tests::runtime_fixture, "network query handles 100 concurrent queries", "[network]")
{
    auto pair = avis::tests::connected_sessions();
    auto echo = pair.first.declare_queryable(
        echo_key, [](incoming_query query) { (void)query.reply(message_buffer::copy_of(query.payload())); });
    REQUIRE(echo);
    avis::tests::wait_until_declarations_arrive(pair.first, pair.second);

    constexpr int count = 100;
    std::vector<std::unique_ptr<started_query>> queries;
    queries.reserve(count);
    for (int index = 0; index < count; ++index)
    {
        queries.push_back(
            std::make_unique<started_query>(pair.second.query(echo_key, text(std::format("query {}", index)), 10s)));
    }

    for (int index = 0; index < count; ++index)
    {
        auto& outcome = queries[static_cast<std::size_t>(index)]->outcome;
        REQUIRE(outcome.wait());
        require_value(outcome);
        CHECK(as_text(outcome.value->span()) == std::format("query {}", index));
    }
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture, "network query fails at once on a closed session or a bad key", "[network]")
{
    auto session =
        avis::tests::open_session(avis::tests::loopback_configuration({ avis::tests::free_loopback_endpoint() }));

    SECTION("a bad key is invalid_key_expression")
    {
        auto reply = sync_wait_result(session.query("avis/test/bad?key", text("hello"), 1s));
        REQUIRE_FALSE(reply);
        CHECK(avis::network::is_error(reply.error(), network_error_kind::invalid_key_expression));
    }

    SECTION("a query made before close and started after is declaration_failed")
    {
        auto sender = session.query(echo_key, text("hello"), 1s);
        session.close();
        auto reply = sync_wait_result(std::move(sender));
        REQUIRE_FALSE(reply);
        CHECK(avis::network::is_error(reply.error(), network_error_kind::declaration_failed));
    }

    SECTION("a queryable can't be declared on a closed session")
    {
        session.close();
        auto declared = session.declare_queryable(echo_key, [](incoming_query) {});
        REQUIRE_FALSE(declared);
        CHECK(avis::network::is_error(declared.error(), network_error_kind::declaration_failed));
    }

    SECTION("closing the session undeclares its queryables")
    {
        auto declared = session.declare_queryable(echo_key, [](incoming_query) {});
        REQUIRE(declared);
        session.close();
        CHECK_FALSE(declared->is_declared());
    }
}

TEST_CASE_METHOD(avis::tests::runtime_fixture, "network query on a session's own queryable", "[network]")
{
    auto session =
        avis::tests::open_session(avis::tests::loopback_configuration({ avis::tests::free_loopback_endpoint() }));
    auto echo = session.declare_queryable(
        "avis/test/query/*/echo", [](incoming_query query) { (void)query.reply(text(query.key())); });
    REQUIRE(echo);

    auto reply = sync_wait_result(session.query("avis/test/query/one/echo", text("hello"), 5s));
    require_reply(reply);
    CHECK(as_text(reply->span()) == "avis/test/query/one/echo");
}

TEST_CASE_METHOD(avis::tests::runtime_fixture, "network query_all collects every reply", "[network]")
{
    auto sessions = avis::tests::connected_sessions();
    const auto reply_with_key = [](const std::string_view prefix)
    {
        return [prefix = std::string{ prefix }](incoming_query query)
        { (void)query.reply(text(prefix + as_text(query.payload()))); };
    };
    auto own = sessions.first.declare_queryable("avis/test/all/a/describe", reply_with_key("near "));
    auto remote = sessions.second.declare_queryable("avis/test/all/b/describe", reply_with_key("far "));
    auto same = sessions.second.declare_queryable("avis/test/all/a/describe", reply_with_key("same "));
    REQUIRE((own && remote && same));
    avis::tests::wait_until_declarations_arrive(sessions.second, sessions.first);

    SECTION("with the replier's Zenoh id and key")
    {
        auto replies = sync_wait_result(sessions.first.query_all("avis/test/all/*/describe", text("hello"), 5s));
        REQUIRE(replies);
        REQUIRE(replies->size() == 3);
        std::ranges::sort(*replies, {}, [](const auto& reply) { return as_text(reply.payload.span()); });
        CHECK(as_text((*replies)[0].payload.span()) == "far hello");
        CHECK((*replies)[0].key == "avis/test/all/b/describe");
        CHECK((*replies)[0].zenoh_id == sessions.second.zenoh_id());
        CHECK(as_text((*replies)[1].payload.span()) == "near hello");
        CHECK((*replies)[1].zenoh_id == sessions.first.zenoh_id());
        CHECK(as_text((*replies)[2].payload.span()) == "same hello"); // the same key, another session
        CHECK((*replies)[2].zenoh_id == sessions.second.zenoh_id());
    }

    SECTION("an error reply is left out")
    {
        auto failing = sessions.second.declare_queryable(
            "avis/test/all/c/describe", [](incoming_query query) { (void)query.reply_error(text("no")); });
        REQUIRE(failing);
        avis::tests::wait_until_declarations_arrive(sessions.second, sessions.first);
        auto replies = sync_wait_result(sessions.first.query_all("avis/test/all/*/describe", text("hello"), 5s));
        REQUIRE(replies);
        CHECK(replies->size() == 3);
    }

    SECTION("one that never answers costs the timeout, not the others' replies")
    {
        std::mutex mutex;
        std::vector<incoming_query> held;
        auto silent = sessions.second.declare_queryable(
            "avis/test/all/c/describe",
            [&](incoming_query query)
            {
                const std::scoped_lock lock{ mutex };
                held.push_back(std::move(query));
            });
        REQUIRE(silent);
        avis::tests::wait_until_declarations_arrive(sessions.second, sessions.first);
        const auto begin = std::chrono::steady_clock::now();
        auto replies = sync_wait_result(sessions.first.query_all("avis/test/all/*/describe", text("hello"), 500ms));
        REQUIRE(replies);
        CHECK(replies->size() == 3);
        CHECK(std::chrono::steady_clock::now() - begin >= 500ms);
        const std::scoped_lock lock{ mutex };
        held.clear();
    }

    SECTION("nothing matches")
    {
        auto replies = sync_wait_result(sessions.first.query_all("avis/test/none/*", text("hello"), 5s));
        REQUIRE(replies);
        CHECK(replies->empty());
    }

    SECTION("a bad key and a stop")
    {
        auto refused = sync_wait_result(sessions.first.query_all("avis/test/bad?key", text("hello"), 1s));
        REQUIRE_FALSE(refused);
        CHECK(avis::network::is_error(refused.error(), network_error_kind::invalid_key_expression));
        stdexec::inplace_stop_source source;
        source.request_stop();
        auto stopped = sync_wait_result(
            stdexec::write_env(
                sessions.first.query_all("avis/test/all/*/describe", text("hello"), 5s),
                stdexec::prop{ stdexec::get_stop_token, source.get_token() }));
        CHECK_FALSE(stopped);
    }
}
