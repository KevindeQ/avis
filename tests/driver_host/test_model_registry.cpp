// The model interface's plumbing (docs/tasks/20-driver-host.md §20.2): the registry of built-in models and their
// schemas, the parameters a model reads, the context and the observation

#include "driver_host/model/model.h"
#include "driver_host/model/parameter_node.h"
#include "driver_host/model/registry.h"
#include "driver_host/model/request_error.h"

#include "avis/log.h"
#include "avis/simulation/parameter_schema.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_exception.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace avis::driver_host::model;
using Catch::Matchers::Message;

namespace
{
    // 05a §4's example
    constexpr std::string_view example_schema = R"(avis_parameters: 1
fields:
  target_speed: { type: number, default: 8.0, minimum: 0.0, maximum: 40.0, unit: m/s, description: "Cruise speed" }
  lookahead:    { type: number, default: 6.0, minimum: 1.0, unit: m, description: "Pure-pursuit look-ahead distance" }
  objects:      { type: enum, values: [ideal_objects, none], default: ideal_objects }
  pid:
    type: map
    fields:
      kp: { type: number, default: 0.5 }
      ki: { type: number, default: 0.05 }
  ignored_classes: { type: list, items: text, default: [] }
)";

    // The smallest model: it stands still
    class parked_model : public driving_model
    {
    public:
        explicit parked_model(const double target_speed) : target_speed_{ target_speed } {}

        avis::result<void> reset(const vehicle_state& initial) override
        {
            state_ = initial;
            return {};
        }

        avis::result<vehicle_state> advance(const advance_input& input) override
        {
            state_.time_ns = input.time_ns;
            return state_;
        }

        avis::result<void> observe(const observation&) override
        {
            return {};
        }

        double target_speed_ = 0.0;

    private:
        vehicle_state state_;
    };

    std::unique_ptr<driving_model> create_parked(context&, const parameter_node& parameters)
    {
        return std::make_unique<parked_model>(parameters.number("target_speed"));
    }

    constexpr model_info parked{
        .name = "test_parked",
        .version = "1.0.0",
        .description = "Stands still",
        .parameters_schema = example_schema,
        .create = create_parked,
    };

    // The interfaces, all doing nothing
    class no_world : public world_services, public privileged_world
    {
    public:
        avis::result<world_description> world_info() override
        {
            return world_description{ .name = "nowhere" };
        }

        avis::result<std::vector<std::optional<ground_sample>>>
            ground(const std::span<const Eigen::Vector3d> points) override
        {
            return std::vector<std::optional<ground_sample>>(points.size());
        }

        avis::result<std::vector<placed_tile>> ground_corridor(std::span<const Eigen::Vector3d>, float) override
        {
            return std::vector<placed_tile>{};
        }

        avis::result<avis::driver_host::model::route> route(std::optional<std::string_view>, bool) override
        {
            return std::unexpected{ make_error(request_error_kind::not_found, "no routes") };
        }

        avis::result<std::vector<tile_handle>> world_geometry(const region&, tile_filter, std::uint8_t) override
        {
            return refused();
        }

        avis::result<std::shared_ptr<const tile_mesh>> tile(const tile_handle&) override
        {
            return refused();
        }

        avis::result<avis::driver_host::model::ideal_objects> ideal_objects(const ideal_objects_request&) override
        {
            return refused();
        }

    private:
        static std::unexpected<avis::error> refused()
        {
            return std::unexpected{ make_error(request_error_kind::refused, "switched off") };
        }
    };

    class no_output : public belief_writer, public debug_draw, public signal_sink, public event_sink
    {
    public:
        entity_id vehicle() const override
        {
            return 7;
        }
        entity_id create(entity_description) override
        {
            return 8;
        }
        void remove(entity_id) override {}
        void set_pose(entity_id, const pose&, bool) override {}
        void set_extent(entity_id, const Eigen::Vector3f&) override {}
        void set_property(entity_id, std::string_view, property_value, std::string_view) override {}
        void remove_property(entity_id, std::string_view) override {}
        void set_geometry(entity_id, std::uint32_t, geometry_chunk) override {}
        void remove_geometry(entity_id, std::uint32_t) override {}
        void clear_geometry(entity_id) override {}
        bool enabled(std::string_view) override
        {
            return false;
        }
        void line(std::string_view, const Eigen::Vector3d&, const Eigen::Vector3d&, const draw_style&) override {}
        void polyline(std::string_view, std::span<const Eigen::Vector3d>, const draw_style&) override {}
        void points(std::string_view, std::span<const Eigen::Vector3d>, const draw_style&) override {}
        void box(std::string_view, const pose&, const Eigen::Vector3d&, const draw_style&) override {}
        void arrow(std::string_view, const Eigen::Vector3d&, const Eigen::Vector3d&, const draw_style&) override {}
        void text(std::string_view, const Eigen::Vector3d&, std::string_view, const draw_style&) override {}
        void signal(std::string_view, double, std::string_view) override {}
        void event(std::string_view, std::string_view) override {}
    };
} // namespace

// What a model's .cpp does; only the test build has this one
AVIS_REGISTER_MODEL(parked);

TEST_CASE("a model registers itself before main", "[driver_host][unit]")
{
    const model_info* const found = built_in_models().find("test_parked");
    REQUIRE(found == &parked);
    CHECK(found->version == "1.0.0");
    CHECK(built_in_models().find("test_parke") == nullptr);
    CHECK(built_in_models().find("") == nullptr);
}

TEST_CASE("every registered model has its own name and a schema that parses", "[driver_host][unit]")
{
    const auto models = built_in_models().all();
    REQUIRE_FALSE(models.empty());
    for (const model_info* const info : models)
    {
        INFO(info->name);
        CHECK_FALSE(info->version.empty());
        CHECK_FALSE(info->description.empty());
        if (!info->parameters_schema.empty())
        {
            const auto schema = avis::simulation::parse_parameter_schema(info->parameters_schema);
            INFO((schema ? std::string{} : schema.error().message));
            CHECK(schema.has_value());
        }
    }
    // In name order, and no name twice (05a §3)
    CHECK(std::ranges::is_sorted(models, {}, &model_info::name));
    CHECK(std::ranges::adjacent_find(models, {}, &model_info::name) == models.end());
}

TEST_CASE("a registry keeps its models in name order", "[driver_host][unit]")
{
    static constexpr model_info a{ .name = "a", .create = create_parked };
    static constexpr model_info b{ .name = "b", .create = create_parked };
    static constexpr model_info c{ .name = "c", .create = create_parked };
    static constexpr model_info other_b{ .name = "b", .create = create_parked };
    model_registry registry;
    CHECK(registry.all().empty());
    CHECK(registry.find("a") == nullptr);
    for (const model_info* const info : { &c, &a, &b })
    {
        registry.add(*info);
    }
    CHECK(std::ranges::equal(registry.all(), std::array{ &a, &b, &c }));
    CHECK(registry.find("b") == &b);

    // A duplicate is kept, so the check above sees it
    registry.add(other_b);
    CHECK(registry.all().size() == 4);
    CHECK(std::ranges::adjacent_find(registry.all(), {}, &model_info::name) != registry.all().end());
}

TEST_CASE("a model reads its effective parameters", "[driver_host][unit]")
{
    const auto schema = avis::simulation::parse_parameter_schema(example_schema);
    REQUIRE(schema);
    const auto validated = avis::simulation::validate_parameters(
        *schema, "target_speed: 12\npid: { kp: 0.75 }\nmine: { deep: [1, 2] }\n", "host.model.parameters");
    const auto parameters = parameter_node::parse(validated.effective_yaml);
    REQUIRE(parameters);

    CHECK(parameters->number("target_speed") == 12.0);
    CHECK(parameters->number("lookahead") == 6.0); // the default
    CHECK(parameters->text("objects") == "ideal_objects");
    CHECK(parameters->number("pid.kp") == 0.75);
    CHECK(parameters->map("pid").number("ki") == 0.05);
    CHECK(parameters->texts("ignored_classes").empty());
    CHECK(parameters->map("mine").integers("deep") == std::vector<std::int64_t>{ 1, 2 }); // unknown: passed on
    CHECK(
        parameters->keys() ==
        std::vector<std::string>{ "target_speed", "lookahead", "objects", "pid", "ignored_classes", "mine" });
    CHECK(parameters->contains("pid.ki"));
    CHECK_FALSE(parameters->contains("pid.kd"));
    CHECK_FALSE(parameters->contains("lookahead.x"));
    CHECK_FALSE(parameters->contains(""));
}

TEST_CASE("parameters have every type of a schema", "[driver_host][unit]")
{
    const auto parameters = parameter_node::parse(
        "gain: 1.5e-1\ncount: -3\non: true\noff: No\nlabel: \"8\"\noffset: [0, -1, 2.5]\n"
        "speeds: [1, 2.5]\nrings: [1, 2]\nflags: [true, false]\nnames: [car, 'two words']\nempty: []\nnone: ~\n"
        "nested: [[1, 2]]\na: { b: { c: 4 } }\n");
    REQUIRE(parameters);
    CHECK(parameters->number("gain") == 0.15);
    CHECK(parameters->integer("count") == -3);
    CHECK(parameters->number("count") == -3.0);
    CHECK(parameters->boolean("on"));
    CHECK_FALSE(parameters->boolean("off"));
    CHECK(parameters->text("label") == "8");
    CHECK(parameters->vector3("offset") == Eigen::Vector3d{ 0.0, -1.0, 2.5 });
    CHECK(parameters->numbers("speeds") == std::vector<double>{ 1.0, 2.5 });
    CHECK(parameters->integers("rings") == std::vector<std::int64_t>{ 1, 2 });
    CHECK(parameters->booleans("flags") == std::vector<bool>{ true, false });
    CHECK(parameters->texts("names") == std::vector<std::string>{ "car", "two words" });
    CHECK(parameters->numbers("empty").empty());
    CHECK_FALSE(parameters->contains("none"));
    CHECK_FALSE(parameters->contains("nested")); // no schema has one

    // A map outlives the node it came from
    parameter_node inner;
    CHECK(inner.keys().empty());
    {
        const auto outer = parameter_node::parse("a: { b: { c: 4 } }");
        REQUIRE(outer);
        inner = outer->map("a").map("b");
    }
    CHECK(inner.integer("c") == 4);
}

TEST_CASE("a parameter a model reads wrongly is named", "[driver_host][unit]")
{
    const auto parameters = parameter_node::parse(
        "gain: fast\ncount: 2.5\nlist: [1, x]\npair: [1, 2]\npid: { kp: 1 }\nhex: 0x10\nbig: inf\n");
    REQUIRE(parameters);
    CHECK_THROWS_MATCHES(parameters->number("missing"), parameter_error, Message("parameter missing: doesn't exist"));
    CHECK_THROWS_MATCHES(parameters->number("gain"), parameter_error, Message("parameter gain: isn't a number"));
    CHECK_THROWS_MATCHES(
        parameters->integer("count"), parameter_error, Message("parameter count: isn't a whole number"));
    CHECK_THROWS_MATCHES(parameters->boolean("gain"), parameter_error, Message("parameter gain: isn't true or false"));
    CHECK_THROWS_MATCHES(parameters->text("pid"), parameter_error, Message("parameter pid: isn't text"));
    CHECK_THROWS_MATCHES(parameters->numbers("list"), parameter_error, Message("parameter list[1]: isn't a number"));
    CHECK_THROWS_MATCHES(parameters->numbers("gain"), parameter_error, Message("parameter gain: isn't a list"));
    CHECK_THROWS_MATCHES(
        parameters->vector3("pair"), parameter_error, Message("parameter pair: isn't a list of 3 numbers"));
    CHECK_THROWS_MATCHES(parameters->map("gain"), parameter_error, Message("parameter gain: isn't a map"));
    CHECK_THROWS_MATCHES(
        parameters->map("pid").number("kd"), parameter_error, Message("parameter pid.kd: doesn't exist"));
    CHECK_THROWS_AS(parameters->number("hex"), parameter_error);
    CHECK_THROWS_AS(parameters->number("big"), parameter_error);

    for (const std::string_view empty : { "", "~", "# nothing\n", "{}" })
    {
        const auto none = parameter_node::parse(empty);
        REQUIRE(none);
        CHECK(none->keys().empty());
    }
    const auto list = parameter_node::parse("[1]");
    REQUIRE_FALSE(list);
    CHECK(list.error().domain == avis::error_domain::parse);
    CHECK(list.error().message == "parameters: expected a mapping");
    const auto broken = parameter_node::parse("a: [");
    REQUIRE_FALSE(broken);
    CHECK(broken.error().message.starts_with("parameters: "));
}

TEST_CASE("the context gives a model its interfaces and the run's facts", "[driver_host][unit]")
{
    no_world world;
    no_output output;
    context context{
        { .world = world,
          .privileged = world,
          .belief = output,
          .debug = output,
          .signals = output,
          .events = output,
          .log = avis::log::get("model.test_parked") },
        { .seed = 5,
          .timestep_ns = 20'000'000,
          .actuation_delay_steps = 2,
          .route = "loop",
          .suggested_thread_count = 3 },
    };
    CHECK(context.seed() == 5);
    CHECK(context.timestep_ns() == 20'000'000);
    CHECK(context.actuation_delay_steps() == 2);
    CHECK(context.route() == "loop");
    CHECK(context.suggested_thread_count() == 3);
    CHECK(context.log().name() == "model.test_parked");
    CHECK(context.belief().vehicle() == 7);
    CHECK(context.world().world_info()->name == "nowhere");
    const auto objects = context.privileged().ideal_objects({});
    REQUIRE_FALSE(objects);
    CHECK(is_error(objects.error(), request_error_kind::refused));
    CHECK_FALSE(is_error(objects.error(), request_error_kind::not_found));
    CHECK(objects.error().domain == avis::error_domain::model);

    // The sensors come after the model
    const auto parameters = parameter_node::parse("target_speed: 3");
    REQUIRE(parameters);
    const auto model = parked.create(context, *parameters);
    REQUIRE(model);
    CHECK(context.sensors().empty());
    context.set_sensors({ { .name = "roof", .kind = sensor_kind::lidar } });
    REQUIRE(context.sensors().size() == 1);
    CHECK(context.sensors()[0].name == "roof");
    CHECK(to_string(context.sensors()[0].kind) == "lidar");

    vehicle_state initial;
    initial.pose.position = { 1.0, 2.0, 3.0 };
    REQUIRE(model->reset(initial));
    CHECK(model->advance({}) == initial);
}

TEST_CASE("an observation finds its samples by sensor name", "[driver_host][unit]")
{
    const std::array positions{ Eigen::Vector3f{ 1.0f, 2.0f, 3.0f } };
    const std::array samples{
        sensor_sample_view{ .name = "roof", .payload = lidar_points_view{ .positions = positions } },
        sensor_sample_view{
            .name = "imu", .kind = sensor_kind::gnss_imu, .payload = gnss_imu_record{ .heading = 1.5 } },
        sensor_sample_view{ .name = "rear", .status = sample_status::no_data },
    };
    const observation input{ .samples = samples };
    REQUIRE(input.sample("roof") != nullptr);
    REQUIRE(input.sample("roof")->lidar() != nullptr);
    CHECK(input.sample("roof")->lidar()->size() == 1);
    CHECK(input.sample("roof")->lidar()->intensity.empty());
    CHECK(input.sample("roof")->gnss_imu() == nullptr);
    REQUIRE(input.sample("imu")->gnss_imu() != nullptr);
    CHECK(input.sample("imu")->gnss_imu()->heading == 1.5);
    CHECK(input.sample("rear")->lidar() == nullptr);
    CHECK(input.sample("front") == nullptr);

    tile_handle handle{ .origin = { 10.0, 0.0, 0.0 } };
    handle.anchor_to_run.translation = { 0.0, 5.0, 0.0 };
    CHECK(handle.mesh_to_run().apply({ 1.0, 1.0, 1.0 }) == Eigen::Vector3d{ 11.0, 6.0, 1.0 });
}
