// The fault firewall and the watchdog (docs/tasks/20-driver-host.md §20.8): the firewall alone, then a model that fails
// on request, behind the step executor, with task 13.13's fake World. The test calls the executor itself. Under ASan,
// which takes access violations itself, there are no structured exceptions here.

#include "driver_host/belief_publisher.h"
#include "driver_host/driver_host_configuration.h"
#include "driver_host/fault_firewall.h"
#include "driver_host/model/registry.h"
#include "driver_host/step_executor.h"
#include "driver_host/tile_payload_cache.h"
#include "driver_host/watchdog.h"
#include "helpers/fake_support.h"
#include "helpers/fake_world.h"
#include "helpers/network_fixture.h"
#include "helpers/temporary_directory.h"

#include "avis/error.h"
#include "avis/geo/cell_id.h"
#include "avis/network/key_expressions.h"
#include "avis/network/protocol/host/control.h"
#include "avis/network/protocol/world/control.h"
#include "avis/network/protocol/world/discovery.h"
#include "avis/runtime.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

using namespace avis::driver_host;
using namespace std::chrono_literals;
using Catch::Matchers::ContainsSubstring;

namespace
{
    namespace tests = avis::tests;
    namespace keys = avis::network::keys;
    namespace protocol = avis::network::protocol;
    namespace control = avis::network::protocol::host;
    namespace pw = avis::network::protocol::world;
    namespace wh = avis::network::protocol::world_host;
    using control::load_status;
    using wh::phase_status;

    constexpr std::string_view session_id = "0123456789abcdef";
    constexpr std::string_view host_id = "host-a";
    constexpr std::string_view world_id = "world-0";
    constexpr std::chrono::milliseconds call_timeout = 10s;
    constexpr std::int64_t dt_ns = 20'000'000;

    // Volatile, so the compiler doesn't see what happens
    int* volatile null_pointer = nullptr;
    const char* volatile bad_text = reinterpret_cast<const char*>(std::uintptr_t{ 0x10 });
    volatile int zero = 0;
    volatile int sink = 0;

    void fail(const std::string_view how)
    {
        if (how == "throw")
        {
            throw std::runtime_error{ "the model threw" };
        }
        if (how == "throw_int")
        {
            throw 7; // NOLINT: whatever a model throws
        }
        if (how == "dereference")
        {
            *null_pointer = 1;
        }
        if (how == "divide")
        {
            sink = 1 / zero;
        }
    }

    // ---- The test model: does `what` in the call `where`

    std::atomic<int> created{ 0 };
    std::atomic<int> destroyed{ 0 };
    std::atomic<int> calls{ 0 }; // reset, advance and observe
    std::atomic<bool> released{ false }; // lets a hanging call go on

    class faulty_model final : public model::driving_model
    {
    public:
        faulty_model(model::context& context, const model::parameter_node& parameters) :
            context_{ context },
            where_{ parameters.text("where") },
            what_{ parameters.text("what") }
        {
            ++created;
            static_cast<void>(act("create"));
        }

        ~faulty_model() override
        {
            ++destroyed;
            if (where_ == "destroy")
            {
                fail(what_);
            }
        }

        avis::result<void> reset(const model::vehicle_state& initial) override
        {
            ++calls;
            state_ = initial;
            return act("reset");
        }

        avis::result<model::vehicle_state> advance(const model::advance_input& input) override
        {
            ++calls;
            state_.time_ns = input.time_ns;
            if (auto done = act("advance"); !done)
            {
                return std::unexpected{ std::move(done).error() };
            }
            return state_;
        }

        avis::result<void> observe(const model::observation&) override
        {
            ++calls;
            return act("observe");
        }

    private:
        avis::result<void> act(const std::string_view where)
        {
            if (where != where_)
            {
                return {};
            }
            if (what_ == "error")
            {
                return std::unexpected{ make_error(avis::generic_error_kind::logic_error, "the model is lost") };
            }
            if (what_ == "bad_text")
            {
                // Faults in the host's code, which reads what the model gave it
                context_.debug().line(std::string_view{ bad_text, 8 }, { 0.0, 0.0, 0.0 }, { 1.0, 0.0, 0.0 });
            }
            while (what_ == "hang" && !released)
            {
                std::this_thread::sleep_for(1ms);
            }
            fail(what_);
            return {};
        }

        model::context& context_;
        std::string where_;
        std::string what_;
        model::vehicle_state state_;
    };

    constexpr model::model_info faulty_info{
        .name = "faulty",
        .version = "1",
        .parameters_schema = R"(avis_parameters: 1
fields:
  where: { type: enum, values: [nowhere, create, reset, advance, observe, destroy], default: nowhere }
  what: { type: enum, values: [error, throw, throw_int, dereference, divide, bad_text, hang], default: error }
)",
        .create = [](model::context& context,
                     const model::parameter_node& parameters) -> std::unique_ptr<model::driving_model>
        { return std::make_unique<faulty_model>(context, parameters); },
    };

    class fault_fixture : public tests::network_fixture
    {
    protected:
        fault_fixture()
        {
            open_sessions(1, 1);
            registry.add(faulty_info);
            created = 0;
            destroyed = 0;
            calls = 0;
            released = false;
            world_process = std::make_unique<tests::fake_world>(world(), tests::fake_world_options{});
            presence.emplace(
                tests::make_liveliness(workbench(), tests::checked_key(keys::workbench_liveliness(session_id))));
            settle();
            tests::wait_until_declarations_arrive(workbench(), world());
            REQUIRE(
                call<pw::connect_reply>(
                    keys::world_rpc(world_id, keys::discovery_method::connect),
                    pw::connect_request{ .protocol_major = 1, .session_id = std::string{ session_id } })
                    .status == protocol::connect_status::ok);
            settle();
            tests::wait_until_declarations_arrive(world(), host());
        }

        ~fault_fixture()
        {
            released = true;
            executor.reset();
        }

        void start(watchdog* watching = nullptr)
        {
            auto started = step_executor::start(
                host(),
                avis::runtime::thread_pool(),
                { .models = &registry,
                  .output = { .belief = &output,
                              .debug = &output,
                              .signals = &output,
                              .events = &output,
                              .steps = &output },
                  .tiles = &tiles,
                  .calls = watching });
            REQUIRE(started);
            executor = std::move(*started);
        }

        template<typename Reply, typename Request>
        Reply call(avis::result<std::string> key, const Request& request)
        {
            return tests::call<Reply>(workbench(), tests::checked_key(std::move(key)), request, call_timeout);
        }

        // The World's load and then the host's
        control::load_reply load(const std::string_view where = "nowhere", const std::string_view what = "error")
        {
            const auto world_run = call<pw::load_reply>(
                keys::session_world_rpc(session_id, world_id, keys::world_method::load),
                pw::load_request{ .timestep_ns = dt_ns,
                                  .hosts = { { .host_id = std::string{ host_id }, .visibility_group = "shared" } } });
            REQUIRE(world_run.status == pw::load_status::ok);
            const auto anchor =
                avis::geo::cell_id::containing({ .latitude_deg = 49.0, .longitude_deg = 8.4 }, avis::geo::anchor_level);
            std::promise<control::load_reply> reply;
            executor->load(
                { .session_id = std::string{ session_id }, .host_id = std::string{ host_id } },
                { .host_setup = std::format(
                      "avis_host_setup: 1\nname: test\nvehicle:\n  contact_mesh: {{ file: contact.glb }}\n"
                      "model: {{ name: faulty, parameters: {{ where: {}, what: {} }} }}\n",
                      where,
                      what),
                  .contact_mesh = { 1, 2, 3 },
                  .world_id = std::string{ world_id },
                  .timestep_ns = dt_ns,
                  .step_count = 10,
                  .run_frame = { .anchor_cell = anchor.value(), .origin_wgs84 = { 49.0, 8.4, 0.0 } },
                  .vehicle_entity = world_run.hosts.at(0).vehicle_entity,
                  .initial_state = world_run.hosts.at(0).initial_state },
                [&reply](control::load_reply answer) { reply.set_value(std::move(answer)); });
            return reply.get_future().get();
        }

        wh::advance_reply advance()
        {
            std::promise<wh::advance_reply> reply;
            executor->advance({}, [&reply](wh::advance_reply answer) { reply.set_value(std::move(answer)); });
            return reply.get_future().get();
        }

        std::future<wh::observe_reply> observe_later()
        {
            auto reply = std::make_shared<std::promise<wh::observe_reply>>();
            auto answered = reply->get_future();
            executor->observe({}, [reply](wh::observe_reply answer) { reply->set_value(std::move(answer)); });
            return answered;
        }

        wh::observe_reply observe()
        {
            return observe_later().get();
        }

        void unload()
        {
            std::promise<void> done;
            executor->unload([&done] { done.set_value(); });
            done.get_future().get();
        }

        model::model_registry registry;
        tests::temporary_directory cache_directory;
        tile_payload_cache tiles{ cache_directory.path(), 1 << 20 };
        belief_publisher output;
        std::unique_ptr<tests::fake_world> world_process;
        std::optional<avis::network::liveliness_token> presence;
        std::unique_ptr<step_executor> executor;
    };

    std::vector<std::filesystem::path> dumps_in(const std::filesystem::path& directory)
    {
        std::vector<std::filesystem::path> dumps;
        for (const auto& entry : std::filesystem::directory_iterator{ directory })
        {
            dumps.push_back(entry.path());
        }
        return dumps;
    }

    driver_host_configuration hang_configuration(const std::chrono::milliseconds after)
    {
        driver_host_configuration configuration;
        configuration.watchdog.hang_dump_after = after;
        return configuration;
    }
} // namespace

// ---- The firewall alone

TEST_CASE("the firewall passes on results and turns exceptions into faults", "[driver_host][fault]")
{
    CHECK(run_guarded([]() -> avis::result<int> { return 7; }) == 7);
    CHECK(run_guarded([]() -> avis::result<void> { return {}; }).has_value());
    const auto moved = run_guarded([]() -> avis::result<std::unique_ptr<int>> { return std::make_unique<int>(3); });
    REQUIRE(moved);
    CHECK(**moved == 3);

    const auto failed = run_guarded(
        []() -> avis::result<int>
        { return std::unexpected{ make_error(avis::generic_error_kind::logic_error, "no") }; });
    REQUIRE_FALSE(failed);
    CHECK(failed.error().kind == fault_kind::failure);
    CHECK(failed.error().message == "no");

    const auto thrown = run_guarded(
        []() -> avis::result<int>
        {
            fail("throw");
            return 1;
        });
    REQUIRE_FALSE(thrown);
    CHECK(thrown.error().kind == fault_kind::exception);
    CHECK(thrown.error().message == "the model threw");

    const auto unknown = run_guarded(
        []() -> avis::result<void>
        {
            fail("throw_int");
            return {};
        });
    REQUIRE_FALSE(unknown);
    CHECK(unknown.error().kind == fault_kind::exception);
    CHECK_FALSE(unknown.error().message.empty());
}

#ifndef __SANITIZE_ADDRESS__
TEST_CASE("the firewall turns structured exceptions into faults", "[driver_host][fault]")
{
    const auto fault_of = [](const std::string_view how)
    {
        const auto outcome = run_guarded(
            [&]() -> avis::result<void>
            {
                fail(how);
                return {};
            });
        REQUIRE_FALSE(outcome);
        CHECK(outcome.error().kind == fault_kind::structured);
        return outcome.error().message;
    };
    CHECK_THAT(
        fault_of("dereference"), ContainsSubstring("access violation (0xC0000005) writing 0x0 at avis_tests.exe+0x"));
    CHECK_THAT(fault_of("divide"), ContainsSubstring("integer division by zero (0xC0000094) at avis_tests.exe+0x"));
    // And again: nothing is left behind
    CHECK_THAT(fault_of("dereference"), ContainsSubstring("access violation"));

    // Any other code too, and from several frames down
    const auto raised = run_guarded(
        []() -> avis::result<void>
        {
            const std::string local = "never destroyed";
            RaiseException(0xE0000042, 0, 0, nullptr);
            return {};
        });
    REQUIRE_FALSE(raised);
    CHECK(raised.error().kind == fault_kind::structured);
    CHECK_THAT(raised.error().message, ContainsSubstring("structured exception (0xE0000042)"));
}
#endif

// ---- A model's calls

TEST_CASE_METHOD(fault_fixture, "a model that returns an error keeps its instance", "[driver_host][fault]")
{
    start();
    REQUIRE(load("observe", "error").status == load_status::ok);
    REQUIRE(advance().status == phase_status::ok);
    const auto reply = observe();
    CHECK(reply.status == phase_status::host_fault);
    CHECK(reply.fault_message == "the model 'faulty' failed in observe: the model is lost");
    CHECK(destroyed == 0);
    REQUIRE(load().status == load_status::ok); // a fresh one
    CHECK(destroyed == 1);
    CHECK(created == 2);
}

TEST_CASE_METHOD(fault_fixture, "a model that throws is destroyed at once", "[driver_host][fault]")
{
    start();
    REQUIRE(load("advance", "throw").status == load_status::ok);
    const auto reply = advance();
    CHECK(reply.status == phase_status::host_fault);
    CHECK(reply.fault_message == "the model 'faulty' failed in advance: the model threw");
    CHECK(destroyed == 1);

    // The service asks for nothing more; if it did, there's no model to call
    const int before = calls;
    CHECK(observe().fault_message == "the model 'faulty' failed in observe: its instance is gone");
    CHECK(calls == before);

    REQUIRE(load().status == load_status::ok);
    CHECK(created == 2);
    CHECK(advance().status == phase_status::ok);
    CHECK(observe().status == phase_status::ok);
}

TEST_CASE_METHOD(fault_fixture, "a load whose model throws leaves no instance", "[driver_host][fault]")
{
    start();
    const auto reset = load("reset", "throw");
    CHECK(reset.status == load_status::load_failed);
    CHECK(reset.message == "the model 'faulty' failed in reset: the model threw");
    CHECK(destroyed == 1);
    const auto create = load("create", "throw");
    CHECK(create.status == load_status::load_failed);
    CHECK(create.message == "the model 'faulty' couldn't be created: the model threw");
    CHECK(created == 2);
    CHECK(load().status == load_status::ok);
}

#ifndef __SANITIZE_ADDRESS__
TEST_CASE_METHOD(fault_fixture, "a model with a structured exception is abandoned", "[driver_host][fault]")
{
    start();
    const struct
    {
        std::string_view what;
        std::string_view text;
    } faults[] = {
        { "dereference", "access violation (0xC0000005) writing 0x0" },
        { "divide", "integer division by zero (0xC0000094)" },
        { "bad_text", "access violation (0xC0000005) reading" },
    };
    int instances = 0;
    for (const auto& fault : faults)
    {
        INFO(fault.what);
        REQUIRE(load("observe", fault.what).status == load_status::ok);
        ++instances;
        REQUIRE(advance().status == phase_status::ok);
        const auto reply = observe();
        CHECK(reply.status == phase_status::host_fault);
        CHECK_THAT(
            reply.fault_message,
            ContainsSubstring(std::format("the model 'faulty' failed in observe: {}", fault.text)));

        // Never called again
        const int before = calls;
        CHECK(advance().status == phase_status::host_fault);
        CHECK(observe().status == phase_status::host_fault);
        CHECK(calls == before);
        unload();
        CHECK(destroyed == 0);
    }

    // The process goes on with a fresh instance
    REQUIRE(load().status == load_status::ok);
    CHECK(created == instances + 1);
    CHECK(advance().status == phase_status::ok);
    CHECK(observe().status == phase_status::ok);
    unload();
    CHECK(destroyed == 1);
}

TEST_CASE_METHOD(fault_fixture, "a load with a structured exception fails", "[driver_host][fault]")
{
    start();
    const auto create = load("create", "dereference");
    CHECK(create.status == load_status::load_failed);
    CHECK_THAT(
        create.message, ContainsSubstring("the model 'faulty' couldn't be created: access violation (0xC0000005)"));
    const auto reset = load("reset", "divide");
    CHECK(reset.status == load_status::load_failed);
    CHECK_THAT(reset.message, ContainsSubstring("the model 'faulty' failed in reset: integer division by zero"));
    CHECK(destroyed == 0);
    REQUIRE(load().status == load_status::ok);
    CHECK(advance().status == phase_status::ok);
}

TEST_CASE_METHOD(fault_fixture, "a fault in a model's destructor is survived", "[driver_host][fault]")
{
    start();
    REQUIRE(load("destroy", "dereference").status == load_status::ok);
    unload();
    CHECK(destroyed == 1);
    REQUIRE(load().status == load_status::ok);
    CHECK(advance().status == phase_status::ok);
}
#endif

// ---- The watchdog

TEST_CASE_METHOD(fault_fixture, "a call that hangs is dumped once and goes on", "[driver_host][fault]")
{
    const tests::temporary_directory directory;
    auto watching =
        watchdog::start(avis::runtime::thread_pool(), hang_configuration(300ms), directory.path() / "dumps");
    REQUIRE(watching);
    REQUIRE(*watching != nullptr);
    start(watching->get());
    REQUIRE(load("observe", "hang").status == load_status::ok);
    REQUIRE(advance().status == phase_status::ok);
    const auto called = std::chrono::steady_clock::now();
    auto reply = observe_later();
    REQUIRE(tests::wait_for([&] { return std::filesystem::exists(directory.path() / "dumps"); }));
    CHECK(std::chrono::steady_clock::now() - called >= 300ms);
    CHECK(reply.wait_for(700ms) == std::future_status::timeout); // it hangs on, and isn't dumped again
    const auto dumps = dumps_in(directory.path() / "dumps");
    REQUIRE(dumps.size() == 1);
    CHECK(dumps[0].filename().string().starts_with("driver_host_hang_"));
    std::string signature(4, ' ');
    std::ifstream file{ dumps[0], std::ios::binary };
    REQUIRE(file.read(signature.data(), 4));
    CHECK(signature == "MDMP");

    released = true;
    CHECK(reply.get().status == phase_status::ok); // not a fault
    executor.reset();
}

TEST_CASE_METHOD(fault_fixture, "short calls aren't dumped", "[driver_host][fault]")
{
    const tests::temporary_directory directory;
    auto watching = watchdog::start(avis::runtime::thread_pool(), hang_configuration(400ms), directory.path());
    REQUIRE(watching);
    start(watching->get());
    REQUIRE(load().status == load_status::ok);
    REQUIRE(advance().status == phase_status::ok);
    const auto end = std::chrono::steady_clock::now() + 1s;
    while (std::chrono::steady_clock::now() < end)
    {
        REQUIRE(observe().status == phase_status::ok);
    }
    std::this_thread::sleep_for(500ms); // nor is the time between calls
    CHECK(dumps_in(directory.path()).empty());
    executor.reset();
}

TEST_CASE_METHOD(fault_fixture, "a hang isn't dumped in debug mode", "[driver_host][fault]")
{
    const tests::temporary_directory directory;
    driver_host_configuration configuration = hang_configuration(50ms);
    configuration.debug.enabled = true;
    auto watching = watchdog::start(avis::runtime::thread_pool(), configuration, directory.path());
    REQUIRE(watching);
    CHECK(*watching == nullptr);
    start(watching->get());
    REQUIRE(load("observe", "hang").status == load_status::ok);
    auto reply = observe_later();
    CHECK(reply.wait_for(500ms) == std::future_status::timeout);
    CHECK(dumps_in(directory.path()).empty());
    released = true;
    reply.get();
}
