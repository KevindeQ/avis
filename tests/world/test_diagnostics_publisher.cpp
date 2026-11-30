// The World's logs and telemetry (docs/tasks/19-world.md §19.16, 02 §5.12, 13 §7): records of info and above, tagged
// with the step in progress, and telemetry every interval reach a Workbench while the World is bound, and only then;
// too many records at once are counted; and the counters of a telemetry message.

#include "application/diagnostics_publisher.h"
#include "helpers/network_fixture.h"
#include "helpers/runtime_fixture.h"
#include "world/world_root.h"

#include "avis/log.h"
#include "avis/network/framing.h"
#include "avis/network/key_expressions.h"
#include "avis/network/subscriber.h"
#include "avis/runtime.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world;

namespace
{
    namespace protocol = network::protocol;
    namespace keys = network::keys;

    constexpr std::string_view session = "0123456789abcdef";

    runtime_configuration diagnostics_runtime_configuration()
    {
        runtime_configuration configuration = avis::tests::small_runtime_configuration();
        configuration.application_threads = 1;
        return configuration;
    }

    template<typename T>
    class received
    {
    public:
        void add(const std::span<const std::byte> frame)
        {
            if (auto decoded = network::decode_message<T>(frame))
            {
                const std::scoped_lock lock{ mutex_ };
                messages_.push_back(std::move(decoded->second));
            }
        }

        std::vector<T> all() const
        {
            const std::scoped_lock lock{ mutex_ };
            return messages_;
        }

    private:
        mutable std::mutex mutex_;
        std::vector<T> messages_;
    };

    class diagnostics_fixture : public avis::tests::network_fixture
    {
    protected:
        diagnostics_fixture() : network_fixture{ diagnostics_runtime_configuration() }
        {
            open_sessions(1, 0);
            auto logs = workbench().declare_subscriber(
                *keys::world_log(session, "world-0"),
                [this](const network::message_view sample) { logs_.add(sample.payload()); });
            REQUIRE(logs.has_value());
            log_subscriber_.emplace(std::move(*logs));
            auto telemetry = workbench().declare_subscriber(
                *keys::world_telemetry(session, "world-0"),
                [this](const network::message_view sample) { telemetry_.add(sample.payload()); });
            REQUIRE(telemetry.has_value());
            telemetry_subscriber_.emplace(std::move(*telemetry));
            avis::tests::wait_until_declarations_arrive(workbench(), world());
        }

        ~diagnostics_fixture()
        {
            publisher_.reset();
            log_subscriber_.reset();
            telemetry_subscriber_.reset();
        }

        void create(const std::size_t log_capacity = 1'024)
        {
            auto publisher = application::diagnostics_publisher::create(
                world(),
                avis::runtime::thread_pool(),
                { .log_key = keys::world_log,
                  .telemetry_key = keys::world_telemetry,
                  .logger = "world",
                  .telemetry =
                      [this]
                  {
                      log::get("world")->warn("from the telemetry"); // on the publisher's thread: not sent
                      return std::vector<protocol::telemetry_counter>{ { .name = "calls", .value = ++calls_ } };
                  },
                  .telemetry_interval = std::chrono::milliseconds{ 20 },
                  .log_capacity = log_capacity });
            REQUIRE(publisher.has_value());
            publisher_ = std::move(*publisher);
        }

        std::optional<protocol::log_record> record(const std::string_view message) const
        {
            const auto records = logs_.all();
            const auto found = std::ranges::find(records, message, &protocol::log_record::message);
            return found != records.end() ? std::optional{ *found } : std::nullopt;
        }

        received<protocol::log_record> logs_;
        received<protocol::telemetry> telemetry_;
        std::optional<network::subscriber> log_subscriber_;
        std::optional<network::subscriber> telemetry_subscriber_;
        double calls_ = 0.0; // the publisher's thread's
        std::unique_ptr<application::diagnostics_publisher> publisher_;
    };
} // namespace

TEST_CASE_METHOD(diagnostics_fixture, "Logs and telemetry reach the Workbench while bound", "[world]")
{
    create();
    const auto world_log = log::get("world");
    world_log->info("before the binding");
    REQUIRE(publisher_->bind(session, "world-0").has_value());

    world_log->info("outside a step");
    world_log->debug("too fine");
    publisher_->step_started(17);
    log::get("rhi")->error("in step 17");
    publisher_->step_ended();
    world_log->warn("after it");
    REQUIRE(avis::tests::wait_for([&] { return record("after it").has_value(); }));

    const auto outside = record("outside a step");
    REQUIRE(outside.has_value());
    CHECK(outside->level == protocol::log_level::info);
    CHECK(outside->logger == "world");
    CHECK_FALSE(outside->has_step());
    CHECK(outside->timestamp_ns > 0);
    const auto in_step = record("in step 17");
    REQUIRE(in_step.has_value());
    CHECK(in_step->level == protocol::log_level::error);
    CHECK(in_step->logger == "rhi");
    CHECK(in_step->step_index == 17);
    CHECK_FALSE(record("after it")->has_step());
    CHECK_FALSE(record("before the binding").has_value());
    CHECK_FALSE(record("too fine").has_value());

    REQUIRE(avis::tests::wait_for([&] { return telemetry_.all().size() >= 3; }));
    const auto telemetry = telemetry_.all();
    CHECK(telemetry[0].counters.at(0).name == "calls");
    CHECK(telemetry[1].counters.at(0).value == telemetry[0].counters.at(0).value + 1.0);
    CHECK_FALSE(record("from the telemetry").has_value());

    publisher_->unbind();
    world_log->info("after the binding");
    REQUIRE(publisher_->bind(session, "world-0").has_value());
    world_log->info("bound again");
    REQUIRE(avis::tests::wait_for([&] { return record("bound again").has_value(); }));
    CHECK_FALSE(record("after the binding").has_value());

    publisher_.reset();
    world_log->info("without a publisher");
    CHECK_FALSE(record("without a publisher").has_value());
}

TEST_CASE_METHOD(diagnostics_fixture, "Too many records at once are counted", "[world]")
{
    create(4);
    REQUIRE(publisher_->bind(session, "world-0").has_value());
    const auto world_log = log::get("world");
    const auto counted = [&]
    {
        return std::ranges::any_of(
            logs_.all(),
            [](const protocol::log_record& r)
            { return r.message.ends_with("log records weren't sent: too many at once"); });
    };
    REQUIRE(
        avis::tests::wait_for(
            [&]
            {
                for (int i = 0; i < 2'000; ++i)
                {
                    world_log->info("record");
                }
                return counted();
            }));
}

TEST_CASE("The telemetry's counters are the store's, the GPU's and the run's", "[world][unit]")
{
    world_store_telemetry store;
    store.resident_tiles = 12;
    store.prefetch_misses = 3;
    store.wait_time = std::chrono::milliseconds{ 2 };
    run_timings run{ .steps = 5 };
    run.phases[{ "", "advance" }] = 40;
    run.phases[{ "host-a", "advance" }] = 30;
    const auto value = [&](const std::optional<rhi::memory_budget>& gpu, const std::string_view name)
    {
        const auto counters = telemetry_counters(store, gpu, run);
        const auto found = std::ranges::find(counters, name, &protocol::telemetry_counter::name);
        return found != counters.end() ? std::optional{ found->value } : std::nullopt;
    };
    const rhi::memory_budget gpu{ .budget = 1'000, .usage = 10 };
    CHECK(value(gpu, "tiles.resident") == 12.0);
    CHECK(value(gpu, "prefetch.misses") == 3.0);
    CHECK(value(gpu, "prefetch.wait_us") == 2'000.0);
    CHECK(value(gpu, "gpu.memory_usage") == 10.0);
    CHECK(value(gpu, "gpu.memory_budget") == 1'000.0);
    CHECK(value(gpu, "run.steps") == 5.0);
    CHECK(value(gpu, "timings.world.advance_us") == 40.0);
    CHECK(value(gpu, "timings.hosts.host-a.advance_us") == 30.0);
    CHECK_FALSE(value(std::nullopt, "gpu.memory_usage").has_value());
}
