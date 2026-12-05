// The model conformance suite (docs/tasks/20-driver-host.md §20.10, docs/design/05a-driver-host.md §2.1): every
// registered model honours the contract on the flat plane and on the synthetic test world; and the suite finds the
// models that don't.

#include "driver_host/model/model.h"
#include "driver_host/model/registry.h"
#include "driver_host/model/request_error.h"
#include "driver_host/model_testing/conformance.h"
#include "driver_host/model_testing/fake_world.h"
#include "driver_host/model_testing/model_bench.h"
#include "driver_host/model_testing/scripted_samples.h"
#include "driver_host/test_models/fault_test_models.h"
#include "helpers/runtime_fixture.h"

#include "avis/world_asset/class_table.h"

#include <Eigen/Core>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace avis::driver_host;
using namespace avis::driver_host::model_testing;
using Catch::Matchers::ContainsSubstring;

namespace
{
    scripted_object car_ahead(const model::vehicle_state& initial, const double distance, const float speed)
    {
        const auto* car = avis::world_asset::avis_class_table().find("car");
        REQUIRE(car != nullptr);
        const Eigen::Vector3d forward = initial.pose.orientation * Eigen::Vector3d::UnitX();
        return { .object = { .track_id = 100,
                             .class_id = car->id,
                             .centre = initial.pose.position + distance * forward + Eigen::Vector3d{ 0.0, 0.0, 0.75 },
                             .extent = { 4.5f, 1.9f, 1.5f },
                             .yaw = static_cast<float>(std::atan2(forward.y(), forward.x())),
                             .velocity = speed * forward.cast<float>() } };
    }

    scripted_samples sensors()
    {
        scripted_samples samples;
        samples.add(plane_lidar("roof", 1.8f, 5));
        samples.add(exact_gnss_imu("imu"));
        scripted_sensor lost = plane_lidar("lost", 1.8f, 7);
        lost.capture = [](std::uint64_t, const model::vehicle_state&)
        { return scripted_sample{ .status = model::sample_status::no_data, .status_message = "nothing there" }; };
        samples.add(std::move(lost));
        return samples;
    }

    // The runs every model has to stand. The worlds outlive them.
    struct suite
    {
        fake_world flat = make_flat_world();
        fake_world refusing = make_flat_world();
        fake_world synthetic = make_synthetic_world();

        std::vector<conformance_case> cases()
        {
            const auto base = [](std::string name, const fake_world& world)
            {
                conformance_case run{ .name = std::move(name), .world = &world, .samples = sensors() };
                run.options.initial = start_of(*world.find_route("recorded_drive"));
                run.options.contacts = [](const std::uint64_t step)
                {
                    return step == 10 ? std::vector<model::contact>{ { .other = 100,
                                                                       .type = model::contact_type::actor,
                                                                       .depth = 0.1f } } :
                                        std::vector<model::contact>{};
                };
                run.options.on_drivable = [](const std::uint64_t step) { return step != 20; };
                return run;
            };
            std::vector<conformance_case> cases;
            cases.push_back(base("flat", flat));
            cases.push_back(base("flat, 50 ms with a delay", flat));
            cases.back().options.timestep_ns = 50'000'000;
            cases.back().options.actuation_delay_steps = 2;
            cases.back().options.seed = 7;
            cases.push_back(base("flat, refusing", refusing));
            cases.back().may_fail = true;
            cases.push_back(base("synthetic", synthetic));
            return cases;
        }

        suite()
        {
            for (fake_world* const world : { &flat, &refusing, &synthetic })
            {
                world->add_object(car_ahead(start_of(*world->find_route("recorded_drive")), 25.0, 2.0f));
            }
            refusing.set_privileged({ .world_geometry = false, .ideal_objects = false });
        }
    };

    std::string joined(const std::vector<std::string>& broken)
    {
        std::string text;
        for (const std::string& one : broken)
        {
            text += one + "\n";
        }
        return text;
    }

    // The worlds are loaded once per test case
    class conformance_fixture : public avis::tests::runtime_fixture
    {
    protected:
        // What the suite says of one of its runs
        std::string verdict(const model::model_info& info, const std::size_t run = 0)
        {
            return joined(check_conformance(info, runs.cases()[run]));
        }

        suite runs;
    };
} // namespace

TEST_CASE_METHOD(conformance_fixture, "Every registered model conforms", "[driver_host][unit]")
{
    const auto models = model::built_in_models().all();
    REQUIRE_FALSE(models.empty());
    for (const model::model_info* const info : models)
    {
        // The fault test models fail on purpose (task 21.4)
        if (std::ranges::contains(test_models::fault_test_model_names, info->name))
        {
            continue;
        }
        CAPTURE(info->name);
        CHECK(joined(check_info(*info)) == "");
        for (const conformance_case& run : runs.cases())
        {
            CHECK(joined(check_conformance(*info, run)) == "");
        }
    }
}

// ---- The suite itself

namespace
{
    enum class flaw
    {
        none,
        moves_at_step_0,
        changes_the_initial_state,
        wrong_time,
        not_finite,
        not_unit,
        jumps,
        bad_signal,
        unknown_entity,
        reads_the_clock,
        clock_in_a_signal,
        global_state,
        random_device,
        depends_on_a_layer,
        asks_for_a_layer,
        throws,
        throws_at_load,
        throws_when_refused,
        fails,
        no_instance
    };

    int calls_ever = 0; // what a model must not have

    // Drives on at a constant speed, with something of every interface, and one flaw
    class flawed_model final : public model::driving_model
    {
    public:
        flawed_model(model::context& context, const flaw flaw) :
            context_{ context },
            flaw_{ flaw },
            random_{ static_cast<std::uint32_t>(flaw == flaw::random_device ? std::random_device{}() : context.seed()) }
        {
            if (flaw_ == flaw::throws_at_load)
            {
                throw std::runtime_error{ "no thanks" };
            }
        }

        avis::result<void> reset(const model::vehicle_state& initial) override
        {
            state_ = initial;
            auto route = context_.world().route(std::nullopt, true);
            if (!route)
            {
                return std::unexpected{ route.error() };
            }
            entity_ = context_.belief().create({ .name = "goal", .local_pose = route->poses.back().pose });
            return {};
        }

        avis::result<model::vehicle_state> advance(const model::advance_input& input) override
        {
            if (flaw_ == flaw::fails && input.step_index == 5)
            {
                return std::unexpected{ make_error(model::request_error_kind::failed, "gave up") };
            }
            if (flaw_ == flaw::throws && input.step_index == 5)
            {
                throw std::runtime_error{ "lost" };
            }
            state_.time_ns = input.time_ns;
            if (input.step_index == 0)
            {
                state_.pose.position.x() += flaw_ == flaw::moves_at_step_0 ? 1.0 : 0.0;
                state_.speed += flaw_ == flaw::changes_the_initial_state ? 0.25 : 0.0;
                return state_;
            }
            double speed = 5.0;
            if (flaw_ == flaw::reads_the_clock)
            {
                speed +=
                    1e-3 * std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
            }
            if (flaw_ == flaw::global_state)
            {
                speed += 1e-6 * ++calls_ever;
            }
            if (flaw_ == flaw::depends_on_a_layer)
            {
                speed += context_.debug().enabled("planner/path") ? 0.1 : 0.0;
            }
            speed += 0.01 * std::generate_canonical<double, 53>(random_);
            state_.speed = speed;
            state_.linear_velocity = { speed, 0.0, 0.0 };
            state_.pose.position +=
                state_.pose.orientation * (1e-9 * static_cast<double>(input.delta_time_ns) * state_.linear_velocity);
            const auto ground = context_.world().ground(std::vector{ state_.pose.position });
            if (!ground)
            {
                return std::unexpected{ ground.error() };
            }
            if (ground->front())
            {
                state_.pose.position.z() = ground->front()->height;
            }
            if (input.step_index == 5)
            {
                switch (flaw_)
                {
                case flaw::wrong_time:
                    ++state_.time_ns;
                    break;
                case flaw::not_finite:
                    state_.acceleration.x() = std::numeric_limits<double>::quiet_NaN();
                    break;
                case flaw::not_unit:
                    state_.pose.orientation.coeffs() *= 1.1;
                    break;
                case flaw::jumps:
                    state_.pose.position.x() += 30.0;
                    break;
                default:
                    break;
                }
            }
            return state_;
        }

        avis::result<void> observe(const model::observation& input) override
        {
            auto objects = context_.privileged().ideal_objects({ .range = 60.0f });
            if (!objects)
            {
                if (flaw_ == flaw::throws_when_refused)
                {
                    throw std::runtime_error{ "but I need them" };
                }
                return std::unexpected{ objects.error() };
            }
            if (objects->step_index != input.step_index)
            {
                throw std::logic_error{ "objects of another step" };
            }
            for (const model::ideal_object& object : objects->objects)
            {
                context_.signals().signal("perception.distance", object.centre.x(), "m");
            }
            if (const auto* sample = input.sample("roof"); sample != nullptr && sample->lidar() != nullptr)
            {
                context_.debug().points(
                    "perception/points", std::vector<Eigen::Vector3d>(sample->lidar()->size(), state_.pose.position));
            }
            if (flaw_ == flaw::asks_for_a_layer && context_.debug().enabled("planner/path"))
            {
                (void)context_.world().world_info(); // only drawing needs it, but it shifts the request index
            }
            context_.debug().line("planner/path", state_.pose.position, Eigen::Vector3d::Zero());
            context_.belief().set_property(entity_, "distance", state_.pose.position.norm(), "m");
            if (!input.contacts.empty())
            {
                context_.events().event("contact", "bumped");
            }
            if (input.step_index == 5 && flaw_ == flaw::bad_signal)
            {
                context_.signals().signal("control.error", std::numeric_limits<double>::infinity());
            }
            if (flaw_ == flaw::clock_in_a_signal)
            {
                context_.signals().signal(
                    "wall", static_cast<double>(std::chrono::steady_clock::now().time_since_epoch().count()));
            }
            if (input.step_index == 5 && flaw_ == flaw::unknown_entity)
            {
                context_.belief().set_pose(entity_ + 1000, {});
            }
            return {};
        }

    private:
        model::context& context_;
        flaw flaw_;
        std::mt19937 random_;
        model::vehicle_state state_;
        model::entity_id entity_ = model::no_entity;
    };

    template<flaw Flaw>
    model::model_info flawed()
    {
        return { .name = "test_flawed",
                 .version = "1",
                 .description = "Drives on",
                 .create = [](model::context& context,
                              const model::parameter_node&) -> std::unique_ptr<model::driving_model>
                 {
                     if (Flaw == flaw::no_instance)
                     {
                         return nullptr;
                     }
                     return std::make_unique<flawed_model>(context, Flaw);
                 } };
    }
} // namespace

TEST_CASE_METHOD(conformance_fixture, "A model that uses everything conforms", "[driver_host][unit]")
{
    for (const conformance_case& run : runs.cases())
    {
        CHECK(joined(check_conformance(flawed<flaw::none>(), run)) == "");
    }
    // It can't go on when it's refused, which it may; where nothing is refused it may not
    conformance_case refused = runs.cases()[2];
    refused.may_fail = false;
    CHECK_THAT(
        joined(check_conformance(flawed<flaw::none>(), refused)),
        ContainsSubstring("fails at step 0: ideal_objects: the host setup switches ideal_objects off"));
}

TEST_CASE_METHOD(conformance_fixture, "The conformance suite finds invalid outputs and failures", "[driver_host][unit]")
{
    CHECK_THAT(verdict(flawed<flaw::moves_at_step_0>()), ContainsSubstring("step 0's pose isn't the initial state"));
    CHECK_THAT(
        verdict(flawed<flaw::changes_the_initial_state>()),
        ContainsSubstring("advance 0 doesn't return the initial state unchanged"));
    CHECK_THAT(verdict(flawed<flaw::wrong_time>()), ContainsSubstring("not at t_5 = 100000000 ns"));
    CHECK_THAT(verdict(flawed<flaw::not_finite>()), ContainsSubstring("acceleration isn't finite"));
    CHECK_THAT(verdict(flawed<flaw::not_unit>()), ContainsSubstring("isn't a unit quaternion"));
    CHECK_THAT(verdict(flawed<flaw::jumps>()), ContainsSubstring("the vehicle jumped"));
    CHECK_THAT(verdict(flawed<flaw::bad_signal>()), ContainsSubstring("'control.error' isn't finite"));
    CHECK_THAT(verdict(flawed<flaw::unknown_entity>()), ContainsSubstring("fails at step 5"));
    CHECK_THAT(verdict(flawed<flaw::fails>()), ContainsSubstring("fails at step 5: gave up"));
    CHECK_THAT(verdict(flawed<flaw::throws>()), ContainsSubstring("fails at step 5: threw: lost"));
    CHECK_THAT(verdict(flawed<flaw::throws_at_load>()), ContainsSubstring("fails at load: threw: no thanks"));
    CHECK_THAT(verdict(flawed<flaw::no_instance>()), ContainsSubstring("fails at load: created no instance"));
    // An exception isn't a way to be refused
    CHECK_THAT(verdict(flawed<flaw::throws_when_refused>(), 2), ContainsSubstring("threw: but I need them"));
}

TEST_CASE_METHOD(conformance_fixture, "The conformance suite finds what isn't deterministic", "[driver_host][unit]")
{
    CHECK_THAT(
        verdict(flawed<flaw::reads_the_clock>()),
        ContainsSubstring("at another speed of the wall clock: advance 1 reports another state"));
    CHECK_THAT(
        verdict(flawed<flaw::clock_in_a_signal>()),
        ContainsSubstring("at another speed of the wall clock: step 0 publishes other frames"));
    CHECK_THAT(verdict(flawed<flaw::global_state>()), ContainsSubstring("advance 1 reports another state"));
    CHECK_THAT(verdict(flawed<flaw::random_device>()), ContainsSubstring("advance 1 reports another state"));
    const std::string layered = verdict(flawed<flaw::depends_on_a_layer>());
    CHECK_THAT(layered, ContainsSubstring("with its debug layers enabled: advance 1 reports another state"));
    CHECK_THAT(layered, !ContainsSubstring("wall clock"));
    CHECK_THAT(
        verdict(flawed<flaw::asks_for_a_layer>()),
        ContainsSubstring("with its debug layers enabled: it makes other requests"));
}

TEST_CASE("The conformance suite checks a model's info", "[driver_host][unit]")
{
    const auto info_of = [](const std::string_view schema)
    {
        model::model_info info = flawed<flaw::none>();
        info.parameters_schema = schema;
        return info;
    };
    CHECK(check_info(info_of("")).empty());
    CHECK(check_info(info_of("avis_parameters: 1\nfields:\n  gain: { type: number, default: 1.0 }\n")).empty());
    CHECK_THAT(joined(check_info(info_of("fields: ["))), ContainsSubstring("the schema doesn't parse"));
    CHECK_THAT(
        joined(check_info(info_of("avis_parameters: 1\nfields:\n  gain: { type: number }\n"))),
        ContainsSubstring("the schema doesn't parse")); // without a default
    CHECK_FALSE(check_info(info_of(
                               "avis_parameters: 1\nfields:\n"
                               "  gain: { type: number, default: 5.0, maximum: 1.0 }\n"))
                    .empty());
    model::model_info info = info_of("");
    info.version = "";
    info.create = nullptr;
    CHECK(check_info(info).size() == 2);
}
