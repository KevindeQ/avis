// Publishers, subscribers, liveliness and payload buffers over loopback sessions (docs/tasks/13-network.md §13.3)

#include "avis/network/error.h"
#include "avis/network/liveliness.h"
#include "avis/network/message_buffer.h"
#include "avis/network/publisher.h"
#include "avis/network/session.h"
#include "avis/network/subscriber.h"

// White-box: where a buffer's bytes live
#include "helpers/network_sessions.h"
#include "helpers/recorded_assertions.h"

#include "avis/network/message_buffer_storage.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;

namespace
{
    using avis::network::liveliness_event;
    using avis::network::message_buffer;
    using avis::network::message_view;
    using avis::network::network_error_kind;
    using avis::network::publisher;
    using avis::network::publisher_options;
    using avis::network::session;
    using avis::network::subscriber;
    using avis::tests::wait_for;

    constexpr std::uint32_t probe = 0xFFFF'FFFF;

    message_buffer numbered(const std::uint32_t number, const std::size_t size = sizeof(std::uint32_t))
    {
        message_buffer buffer{ std::max(size, sizeof(number)) };
        std::ranges::fill(buffer.span(), std::byte{ 0x5A });
        std::memcpy(buffer.data(), &number, sizeof(number));
        return buffer;
    }

    std::uint32_t number_of(const std::span<const std::byte> payload)
    {
        std::uint32_t number = 0;
        if (payload.size() >= sizeof(number))
        {
            std::memcpy(&number, payload.data(), sizeof(number));
        }
        return number;
    }

    // Declarations reach the other session asynchronously: put probes until the subscriber has seen one
    void until_routed(publisher& sender, const std::atomic<int>& probes_seen)
    {
        REQUIRE(wait_for(
            [&]
            {
                REQUIRE(sender.put(numbered(probe)).has_value());
                return probes_seen.load() > 0;
            }));
    }

    template<typename T>
    T value_of(avis::result<T> result)
    {
        if (!result)
        {
            FAIL(result.error().message);
        }
        return *std::move(result);
    }
} // namespace

TEST_CASE("message_buffer owns, copies and moves its bytes", "[network][unit]")
{
    const message_buffer empty;
    CHECK(empty.empty());
    CHECK(empty.size() == 0);
    CHECK(empty.span().empty());

    message_buffer buffer{ 16 };
    CHECK(buffer.size() == 16);
    std::ranges::fill(buffer.span(), std::byte{ 7 });

    const message_buffer copy = buffer.clone();
    REQUIRE(copy.size() == 16);
    CHECK(copy.data() != buffer.data());
    buffer.span()[0] = std::byte{ 9 };
    CHECK(copy.span()[0] == std::byte{ 7 });

    const std::byte* const bytes = buffer.data();
    message_buffer moved = std::move(buffer);
    CHECK(moved.data() == bytes);
    CHECK(buffer.empty()); // NOLINT(bugprone-use-after-move): moved-from is empty by contract

    const std::byte raw[]{ std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 } };
    const message_view view{ "avis/test/key", raw };
    CHECK(view.key() == "avis/test/key");
    const message_buffer kept = message_buffer::copy_of(view);
    CHECK(std::ranges::equal(kept.span(), raw));
    CHECK(message_buffer{ 0 }.empty());
    CHECK_FALSE(avis::network::detail::message_buffer_access::is_shared_memory(kept));
}

TEST_CASE("1,000 reliable puts arrive in order, and a 32 MiB payload arrives intact", "[network]")
{
    auto [sending, receiving] = avis::tests::connected_sessions();

    std::mutex mutex;
    std::vector<std::uint32_t> received;
    std::vector<std::byte> large;
    std::string large_key;
    std::atomic<int> probes{ 0 };
    std::atomic<bool> large_arrived{ false };

    constexpr std::size_t large_size = 32u << 20;
    subscriber listener = value_of(receiving.declare_subscriber(
        "avis/test/ordered",
        [&](const message_view sample)
        {
            const std::uint32_t number = number_of(sample.payload());
            if (number == probe)
            {
                ++probes;
                return;
            }
            const std::scoped_lock lock{ mutex };
            if (sample.payload().size() == large_size)
            {
                large.assign(sample.payload().begin(), sample.payload().end());
                large_key = std::string{ sample.key() };
                large_arrived = true;
                return;
            }
            received.push_back(number);
        }));
    CHECK(listener.is_declared());
    CHECK(listener.key() == "avis/test/ordered");

    publisher sender = value_of(sending.declare_publisher("avis/test/ordered"));
    CHECK(sender.options() == publisher_options{});
    CHECK(sender.options().reliability == avis::network::reliability::reliable);
    CHECK(sender.options().congestion == avis::network::congestion_control::block);
    until_routed(sender, probes);

    for (std::uint32_t number = 0; number < 1'000; ++number)
    {
        REQUIRE(sender.put(numbered(number, 64)).has_value());
    }
    REQUIRE(wait_for(
        [&]
        {
            const std::scoped_lock lock{ mutex };
            return received.size() >= 1'000;
        }));
    {
        const std::scoped_lock lock{ mutex };
        REQUIRE(received.size() == 1'000);
        for (std::uint32_t number = 0; number < 1'000; ++number)
        {
            REQUIRE(received[number] == number);
        }
    }

    message_buffer payload = value_of(sending.allocate(sender, large_size));
    for (std::size_t index = 0; index < payload.size(); ++index)
    {
        payload.span()[index] = static_cast<std::byte>((index * 31 + index / 4096) & 0xFF);
    }
    std::memcpy(payload.data(), "LRGE", 4); // not a probe
    const message_buffer expected = payload.clone();
    REQUIRE(sender.put(std::move(payload)).has_value());
    REQUIRE(wait_for([&] { return large_arrived.load(); }, 30s));
    const std::scoped_lock lock{ mutex };
    CHECK(large_key == "avis/test/ordered");
    CHECK(std::ranges::equal(large, expected.span()));
}

TEST_CASE("a best-effort publisher with drop never blocks on a slow subscriber", "[network]")
{
    auto [sending, receiving] = avis::tests::connected_sessions();

    std::atomic<int> probes{ 0 };
    std::atomic<int> received{ 0 };
    subscriber slow = value_of(receiving.declare_subscriber(
        "avis/test/slow",
        [&](const message_view sample)
        {
            if (number_of(sample.payload()) == probe)
            {
                ++probes;
                return;
            }
            ++received;
            std::this_thread::sleep_for(50ms);
        }));

    publisher sender = value_of(sending.declare_publisher(
        "avis/test/slow",
        publisher_options{ .reliability = avis::network::reliability::best_effort,
                           .congestion = avis::network::congestion_control::drop }));
    until_routed(sender, probes);

    // 400 × 256 KiB would take 20 s at the subscriber's pace; dropping, the puts finish in well under that
    constexpr int puts = 400;
    const auto start = std::chrono::steady_clock::now();
    for (int index = 0; index < puts; ++index)
    {
        REQUIRE(sender.put(numbered(static_cast<std::uint32_t>(index), 256u << 10)).has_value());
    }
    const auto elapsed = std::chrono::steady_clock::now() - start;
    CAPTURE(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count(), received.load());
    CHECK(elapsed < 5s);
    CHECK(received.load() < puts);
}

TEST_CASE("a subscriber gets no handler call once it's destroyed", "[network]")
{
    auto [sending, receiving] = avis::tests::connected_sessions();

    std::atomic<int> calls{ 0 };
    std::atomic<bool> destroyed{ false };
    std::atomic<int> calls_after_destruction{ 0 };
    std::optional<subscriber> listener{ value_of(receiving.declare_subscriber(
        "avis/test/inflight",
        [&](message_view)
        {
            if (destroyed.load())
            {
                ++calls_after_destruction;
            }
            ++calls;
            std::this_thread::sleep_for(1ms);
        })) };

    publisher sender = value_of(sending.declare_publisher("avis/test/inflight"));
    std::atomic<bool> stop{ false };
    std::thread flood{ [&]
                       {
                           std::uint32_t number = 0;
                           while (!stop.load())
                           {
                               (void)sender.put(numbered(number++, 1024));
                           }
                       } };

    REQUIRE(wait_for([&] { return calls.load() >= 20; }));
    listener.reset();
    destroyed = true;
    const int calls_at_destruction = calls.load();
    std::this_thread::sleep_for(300ms);
    stop = true;
    flood.join();

    CHECK(calls_after_destruction.load() == 0);
    CHECK(calls.load() == calls_at_destruction);
}

TEST_CASE("a handler may destroy its own subscriber, and its exceptions are contained", "[network]")
{
    auto [sending, receiving] = avis::tests::connected_sessions();

    std::mutex mutex;
    std::optional<subscriber> self_destroying;
    std::atomic<int> calls{ 0 };
    {
        const std::scoped_lock lock{ mutex };
        self_destroying.emplace(value_of(receiving.declare_subscriber(
            "avis/test/self",
            [&](message_view)
            {
                ++calls;
                const std::scoped_lock inner{ mutex };
                self_destroying.reset(); // must not deadlock waiting for this very call
            })));
    }

    std::atomic<int> throws{ 0 };
    subscriber throwing = value_of(receiving.declare_subscriber(
        "avis/test/self",
        [&](message_view)
        {
            ++throws;
            throw std::runtime_error{ "handler failure" };
        }));

    publisher sender = value_of(sending.declare_publisher("avis/test/self"));
    REQUIRE(wait_for(
        [&]
        {
            REQUIRE(sender.put(numbered(1)).has_value());
            return calls.load() > 0 && throws.load() > 1;
        }));
    {
        const std::scoped_lock lock{ mutex };
        CHECK_FALSE(self_destroying.has_value());
    }
    // One call only: the subscriber is gone after the first
    std::this_thread::sleep_for(100ms);
    CHECK(calls.load() == 1);
    CHECK(throwing.is_declared());
}

TEST_CASE("a handler can't close its own session", "[network]")
{
    auto [sending, receiving] = avis::tests::connected_sessions();
    const avis::tests::recorded_assertions assertions;

    std::atomic<int> calls{ 0 };
    subscriber closer = value_of(receiving.declare_subscriber(
        "avis/test/close",
        [&](message_view)
        {
            receiving.close();
            ++calls;
        }));
    publisher sender = value_of(sending.declare_publisher("avis/test/close"));
    REQUIRE(wait_for(
        [&]
        {
            REQUIRE(sender.put(numbered(1)).has_value());
            return calls.load() > 0;
        }));
    CHECK(receiving.is_open());
#ifndef NDEBUG
    CHECK(assertions.contains("called from one of the session's own handlers"));
#endif
}

TEST_CASE("liveliness tokens appear and disappear, including those declared before the watch", "[network]")
{
    auto [declaring, watching] = avis::tests::connected_sessions();

    std::optional<avis::network::liveliness_token> early =
        value_of(declaring.declare_liveliness("avis/test/alive/early"));
    CHECK(early->is_declared());
    CHECK(early->key() == "avis/test/alive/early");

    std::mutex mutex;
    std::vector<std::pair<std::string, liveliness_event>> events;
    const auto saw = [&](const std::string& key, const liveliness_event event)
    {
        const std::scoped_lock lock{ mutex };
        return std::ranges::find(events, std::pair{ key, event }) != events.end();
    };

    avis::network::liveliness_watch watch = value_of(watching.watch_liveliness(
        "avis/test/alive/*",
        [&](const std::string_view key, const liveliness_event event)
        {
            const std::scoped_lock lock{ mutex };
            events.emplace_back(std::string{ key }, event);
        }));
    CHECK(watch.is_declared());

    // Declared before the watch, reported through Zenoh's history
    CHECK(wait_for([&] { return saw("avis/test/alive/early", liveliness_event::appeared); }));

    early.reset();
    CHECK(wait_for([&] { return saw("avis/test/alive/early", liveliness_event::disappeared); }));

    avis::network::liveliness_token late = value_of(declaring.declare_liveliness("avis/test/alive/late"));
    CHECK(wait_for([&] { return saw("avis/test/alive/late", liveliness_event::appeared); }));

    // Closing the declaring session withdraws its tokens, well within the 10 s lease
    const auto closing = std::chrono::steady_clock::now();
    declaring.close();
    CHECK_FALSE(late.is_declared());
    CHECK(wait_for([&] { return saw("avis/test/alive/late", liveliness_event::disappeared); }, 10s));
    CHECK(std::chrono::steady_clock::now() - closing < 10s);

    CHECK(avis::network::to_string(liveliness_event::appeared) == "appeared");
    CHECK(avis::network::to_string(liveliness_event::disappeared) == "disappeared");
}

TEST_CASE("with shared memory disabled, a shared-memory publisher allocates on the heap", "[network]")
{
    auto [sending, receiving] = avis::tests::connected_sessions();
    REQUIRE_FALSE(sending.configuration().shared_memory.enabled);

    std::atomic<int> probes{ 0 };
    std::mutex mutex;
    std::optional<message_buffer> kept;
    subscriber listener = value_of(receiving.declare_subscriber(
        "avis/test/heap",
        [&](const message_view sample)
        {
            if (number_of(sample.payload()) == probe)
            {
                ++probes;
                return;
            }
            const std::scoped_lock lock{ mutex };
            kept = message_buffer::copy_of(sample);
        }));

    publisher sender =
        value_of(sending.declare_publisher("avis/test/heap", publisher_options{ .shared_memory = true }));
    CHECK(sender.options().shared_memory);
    until_routed(sender, probes);

    message_buffer payload = value_of(sending.allocate(sender, 6u << 20));
    CHECK(payload.size() == 6u << 20);
    CHECK_FALSE(avis::network::detail::message_buffer_access::is_shared_memory(payload));
    std::ranges::fill(payload.span(), std::byte{ 0x33 });
    REQUIRE(sender.put(std::move(payload)).has_value());

    REQUIRE(wait_for(
        [&]
        {
            const std::scoped_lock lock{ mutex };
            return kept.has_value();
        }));
    const std::scoped_lock lock{ mutex };
    CHECK(kept->size() == 6u << 20);
    CHECK(std::ranges::all_of(kept->span(), [](const std::byte value) { return value == std::byte{ 0x33 }; }));
}

TEST_CASE("declarations fail cleanly on bad keys, closed sessions and foreign publishers", "[network]")
{
    auto [first, second] = avis::tests::connected_sessions();

    const auto bad_key = first.declare_publisher("avis//test");
    REQUIRE_FALSE(bad_key.has_value());
    CHECK(avis::network::is_error(bad_key.error(), network_error_kind::invalid_key_expression));
    CHECK(bad_key.error().message.contains("avis//test"));
    CHECK(
        avis::network::is_error(
            first.declare_subscriber("", [](message_view) {}).error(), network_error_kind::invalid_key_expression));

    // A publisher of another session
    publisher foreign = value_of(second.declare_publisher("avis/test/foreign"));
    const auto allocated = first.allocate(foreign, 16);
    REQUIRE_FALSE(allocated.has_value());
    CHECK(avis::network::is_error(allocated.error(), network_error_kind::declaration_failed));

    publisher own = value_of(first.declare_publisher("avis/test/closed"));
    subscriber listening = value_of(first.declare_subscriber("avis/test/closed", [](message_view) {}));
    avis::network::liveliness_token token = value_of(first.declare_liveliness("avis/test/closed"));
    first.close();

    // Closing undeclared everything; the wrappers outlive the session safely
    CHECK_FALSE(own.is_declared());
    CHECK_FALSE(listening.is_declared());
    CHECK_FALSE(token.is_declared());
    const auto put = own.put(numbered(1));
    REQUIRE_FALSE(put.has_value());
    CHECK(avis::network::is_error(put.error(), network_error_kind::declaration_failed));

    CHECK(
        avis::network::is_error(
            first.declare_publisher("avis/test/x").error(), network_error_kind::declaration_failed));
    CHECK(
        avis::network::is_error(
            first.declare_subscriber("avis/test/x", [](message_view) {}).error(),
            network_error_kind::declaration_failed));
    CHECK(
        avis::network::is_error(
            first.declare_liveliness("avis/test/x").error(), network_error_kind::declaration_failed));
    CHECK(
        avis::network::is_error(
            first.watch_liveliness("avis/test/*", [](std::string_view, liveliness_event) {}).error(),
            network_error_kind::declaration_failed));
    CHECK(avis::network::is_error(first.allocate(own, 16).error(), network_error_kind::declaration_failed));

    // Moving a declaration keeps it declared; the moved-from one is empty
    publisher moved = std::move(foreign);
    CHECK(moved.is_declared());
    CHECK_FALSE(foreign.is_declared()); // NOLINT(bugprone-use-after-move)
    CHECK(foreign.key().empty());
    CHECK(avis::network::is_error(foreign.put(numbered(1)).error(), network_error_kind::declaration_failed));
}
