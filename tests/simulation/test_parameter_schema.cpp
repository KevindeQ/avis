// Parameter schemas (docs/tasks/15-scenario.md §15.7)

#include "avis/simulation/parameter_schema.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

using namespace avis;
using namespace avis::simulation;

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

    // Every type, for the validation tests
    constexpr std::string_view all_types_schema = R"(avis_parameters: 1
fields:
  gain: { type: number, default: 1.5, minimum: 0, maximum: 10 }
  count: { type: integer, default: 3, minimum: 1, maximum: 8 }
  enabled: { type: boolean, default: true }
  label: { type: text, default: front }
  mode: { type: enum, values: [fast, precise], default: fast }
  offset: { type: vector3, default: [0, 0, 1.5], minimum: -5, maximum: 5 }
  rings: { type: list, items: integer, default: [1, 2], minimum: 1, maximum: 4 }
  noise:
    type: map
    fields:
      sigma: { type: number, default: 0.02, minimum: 0 }
      model:
        type: map
        fields:
          kind: { type: enum, values: [gaussian, uniform], default: gaussian }
)";

    parameter_schema parsed(const std::string_view text)
    {
        result<parameter_schema> schema = parse_parameter_schema(text);
        INFO((schema ? std::string{} : schema.error().message));
        REQUIRE(schema.has_value());
        return std::move(*schema);
    }

    // The schema's error message, which must start with path
    std::string failure(const std::string_view text, const std::string_view path)
    {
        const result<parameter_schema> schema = parse_parameter_schema(text);
        REQUIRE_FALSE(schema.has_value());
        CHECK(schema.error().domain == error_domain::parse);
        INFO(schema.error().message);
        CHECK(schema.error().message.starts_with(std::format("{}: ", path)));
        return schema.error().message;
    }

    // A schema with one field written as given
    std::string one_field(const std::string_view field)
    {
        return std::format("avis_parameters: 1\nfields:\n  f: {}\n", field);
    }

    std::string all_messages(const std::vector<diagnostic>& diagnostics)
    {
        std::string text;
        for (const diagnostic& d : diagnostics)
        {
            text += std::format("{}: {}\n", to_string(d.severity), format_diagnostic(d));
        }
        return text;
    }

    // The only diagnostic, which must be at path
    diagnostic only(const parameter_validation& validation, const std::string_view path)
    {
        INFO(all_messages(validation.diagnostics));
        REQUIRE(validation.diagnostics.size() == 1);
        CHECK(validation.diagnostics[0].path == path);
        return validation.diagnostics[0];
    }
} // namespace

TEST_CASE("parameter schema: 05a's example parses", "[simulation][unit]")
{
    const parameter_schema schema = parsed(example_schema);
    REQUIRE(schema.fields.size() == 5);
    CHECK(schema.fields[0].name == "target_speed");
    CHECK(schema.fields[4].name == "ignored_classes");

    const parameter_field& speed = *schema.field("target_speed");
    CHECK(speed.type == parameter_type::number);
    CHECK(speed.default_value == parameter_value{ 8.0 });
    CHECK(speed.default_yaml == "8.0");
    CHECK(speed.minimum == 0.0);
    CHECK(speed.maximum == 40.0);
    CHECK(speed.unit == "m/s");
    CHECK(speed.description == "Cruise speed");

    const parameter_field& objects = *schema.field("objects");
    CHECK(objects.type == parameter_type::enumeration);
    CHECK(objects.values == std::vector<std::string>{ "ideal_objects", "none" });
    CHECK(objects.default_value == parameter_value{ std::string{ "ideal_objects" } });

    const parameter_field& pid = *schema.field("pid");
    CHECK(pid.type == parameter_type::map);
    CHECK_FALSE(pid.default_value.has_value());
    REQUIRE(pid.fields.size() == 2);
    CHECK(schema.find("pid.ki") == pid.field("ki"));
    CHECK(schema.find("pid.ki")->default_value == parameter_value{ 0.05 });
    CHECK(schema.find("pid.kd") == nullptr);
    CHECK(schema.find("target_speed.x") == nullptr);

    const parameter_field& ignored = *schema.field("ignored_classes");
    CHECK(ignored.type == parameter_type::list);
    CHECK(ignored.items == parameter_type::text);
    CHECK(ignored.default_value == parameter_value{ std::vector<parameter_scalar>{} });
    CHECK(ignored.default_yaml == "[]");

    CHECK(parsed(all_types_schema).find("noise.model.kind")->values.size() == 2);
    CHECK(parsed("avis_parameters: 1\n").fields.empty());
}

TEST_CASE("parameter schema: a malformed schema fails with the field's path", "[simulation][unit]")
{
    failure("fields: {}\n", "avis_parameters");
    failure("avis_parameters: 2\nfields: {}\n", "avis_parameters");
    failure("avis_parameters: 1\nfield: {}\n", "field");
    failure("avis_parameters: 1\nfields: [a]\n", "fields");
    failure(one_field("number"), "f");
    failure(one_field("{ default: 1 }"), "f.type");
    CHECK(
        failure(one_field("{ type: float, default: 1 }"), "f.type").find("'float' isn't a type") != std::string::npos);
    failure(one_field("{ type: number }"), "f.default");
    CHECK(failure(one_field("{ type: number, default: fast }"), "f.default") == "f.default: 'fast' isn't a number");
    CHECK(
        failure(one_field("{ type: number, default: 50, maximum: 40 }"), "f.default") ==
        "f.default: 50 is above the maximum 40");
    failure(one_field("{ type: integer, default: 1.5 }"), "f.default");
    failure(one_field("{ type: boolean, default: maybe }"), "f.default");
    failure(one_field("{ type: number, default: 1, minimum: 5, maximum: 2 }"), "f.minimum");
    failure(one_field("{ type: number, default: 1, colour: red }"), "f.colour");
    failure(one_field("{ type: text, default: a, minimum: 0 }"), "f.minimum");
    failure(one_field("{ type: enum, default: a }"), "f.values");
    failure(one_field("{ type: enum, values: [], default: a }"), "f.values");
    failure(one_field("{ type: enum, values: [a, a], default: a }"), "f.values[1]");
    CHECK(
        failure(one_field("{ type: enum, values: [a, b], default: c }"), "f.default") ==
        "f.default: 'c' isn't one of a, b");
    failure(one_field("{ type: number, values: [a], default: 1 }"), "f.values");
    failure(one_field("{ type: list, default: [] }"), "f.items");
    failure(one_field("{ type: list, items: vector3, default: [] }"), "f.items");
    failure(one_field("{ type: list, items: number, default: [1, x] }"), "f.default");
    failure(one_field("{ type: list, items: number, default: [1], minimum: 2 }"), "f.default");
    failure(one_field("{ type: text, items: number, default: a }"), "f.items");
    failure(one_field("{ type: vector3, default: [1, 2] }"), "f.default");
    failure(one_field("{ type: map }"), "f.fields");
    failure(one_field("{ type: map, default: {}, fields: {} }"), "f.default");
    failure(one_field("{ type: number, default: 1, fields: {} }"), "f.fields");
    failure(one_field("{ type: map, fields: { kp: { type: number } } }"), "f.kp.default");
    failure(
        one_field("{ type: map, fields: { inner: { type: map, fields: { x: { type: nope } } } } }"), "f.inner.x.type");
    failure("avis_parameters: 1\nfields:\n  a.b: { type: number, default: 1 }\n", "a.b");

    const result<parameter_schema> syntax = parse_parameter_schema("avis_parameters: [1\n");
    REQUIRE_FALSE(syntax.has_value());
    CHECK(syntax.error().message.starts_with("YAML syntax error"));
}

TEST_CASE("parameter schema: an empty block gives the defaults", "[simulation][unit]")
{
    const parameter_schema schema = parsed(example_schema);
    for (const std::string_view empty : { "", "{}", "~" })
    {
        INFO(empty);
        const parameter_validation validation = validate_parameters(schema, empty, "host.model.parameters");
        CHECK(validation.diagnostics.empty());
        CHECK(validation.effective_yaml == R"(target_speed: 8.0
lookahead: 6.0
objects: ideal_objects
pid:
  kp: 0.5
  ki: 0.05
ignored_classes: [])");
    }

    // A schema without fields gives an empty block
    CHECK(validate_parameters(parsed("avis_parameters: 1\n"), "", "p").effective_yaml == "{}");
}

TEST_CASE("parameter schema: type, range, enum and vector3 errors carry the path", "[simulation][unit]")
{
    const parameter_schema schema = parsed(all_types_schema);
    const auto check_error = [&](const std::string_view block, const std::string_view path)
    {
        INFO(block);
        const diagnostic d = only(validate_parameters(schema, block, "host-a.sensors[0].parameters"), path);
        CHECK(d.severity == diagnostic_severity::error);
        CHECK_FALSE(d.location.has_value());
        return d.message;
    };
    CHECK(check_error("gain: high", "host-a.sensors[0].parameters.gain") == "'high' isn't a number");
    CHECK(check_error("gain: 12", "host-a.sensors[0].parameters.gain") == "12 is above the maximum 10");
    CHECK(check_error("gain: -0.5", "host-a.sensors[0].parameters.gain") == "-0.5 is below the minimum 0");
    CHECK(check_error("gain: [1]", "host-a.sensors[0].parameters.gain") == "must be a number");
    CHECK(check_error("count: 2.5", "host-a.sensors[0].parameters.count") == "'2.5' isn't a whole number");
    CHECK(check_error("count: 9", "host-a.sensors[0].parameters.count") == "9 is above the maximum 8");
    CHECK(check_error("enabled: sometimes", "host-a.sensors[0].parameters.enabled") == "must be true or false");
    CHECK(check_error("label: { a: 1 }", "host-a.sensors[0].parameters.label") == "must be text");
    CHECK(check_error("mode: slow", "host-a.sensors[0].parameters.mode") == "'slow' isn't one of fast, precise");
    CHECK(
        check_error("offset: [1, 2]", "host-a.sensors[0].parameters.offset") ==
        "must be a list of 3 numbers: [x, y, z]");
    CHECK(check_error("offset: [1, 2, x]", "host-a.sensors[0].parameters.offset") == "[2] 'x' isn't a number");
    CHECK(check_error("offset: [1, 6, 0]", "host-a.sensors[0].parameters.offset") == "[1] 6 is above the maximum 5");
    CHECK(
        check_error("noise: { sigma: -1 }", "host-a.sensors[0].parameters.noise.sigma") == "-1 is below the minimum 0");
    CHECK(check_error("noise: 3", "host-a.sensors[0].parameters.noise") == "must be a map");
    CHECK(
        check_error("noise: { model: { kind: pink } }", "host-a.sensors[0].parameters.noise.model.kind") ==
        "'pink' isn't one of gaussian, uniform");

    // Every problem, not just the first
    const parameter_validation many = validate_parameters(schema, "gain: x\nmode: slow\ncount: 0", "p");
    CHECK(many.diagnostics.size() == 3);

    // A block that isn't a map
    only(validate_parameters(schema, "[1, 2]", "p"), "p");
    only(validate_parameters(schema, "a: [1", "p"), "p");
}

TEST_CASE("parameter schema: unknown keys warn and pass through untouched", "[simulation][unit]")
{
    const parameter_schema schema = parsed(example_schema);
    const parameter_validation validation = validate_parameters(
        schema, "target_speed: 12\nfuture: { a: 1, b: [x, y] }\npid: { kd: 0.1 }", "host.model.parameters");
    INFO(all_messages(validation.diagnostics));
    REQUIRE(validation.diagnostics.size() == 2);
    CHECK(validation.diagnostics[0].path == "host.model.parameters.pid.kd");
    CHECK(validation.diagnostics[0].severity == diagnostic_severity::warning);
    CHECK(validation.diagnostics[1].path == "host.model.parameters.future");
    CHECK(validation.diagnostics[1].severity == diagnostic_severity::warning);
    CHECK(validation.effective_yaml == R"(target_speed: 12
lookahead: 6.0
objects: ideal_objects
pid:
  kp: 0.5
  ki: 0.05
  kd: 0.1
ignored_classes: []
future:
  a: 1
  b: [x, y])");
}

TEST_CASE("parameter schema: nested maps and list lengths", "[simulation][unit]")
{
    const parameter_schema schema = parsed(all_types_schema);

    // A partly given nested map gets the rest of its defaults
    const parameter_validation nested = validate_parameters(schema, "noise: { model: {} }\nrings: [4]", "p");
    CHECK(nested.diagnostics.empty());
    CHECK(nested.effective_yaml == R"(gain: 1.5
count: 3
enabled: true
label: front
mode: fast
offset: [0, 0, 1.5]
rings: [4]
noise:
  sigma: 0.02
  model:
    kind: gaussian)");

    CHECK(
        only(validate_parameters(schema, "rings: []", "p"), "p.rings").message == "has 0 items; at least 1 are needed");
    CHECK(
        only(validate_parameters(schema, "rings: [1, 2, 3, 4, 5]", "p"), "p.rings").message ==
        "has 5 items; at most 4 are allowed");
    CHECK(
        only(validate_parameters(schema, "rings: [1, two]", "p"), "p.rings").message ==
        "[1] 'two' isn't a whole number");
    CHECK(only(validate_parameters(schema, "rings: 3", "p"), "p.rings").message == "must be a list of integer");
}

TEST_CASE("parameter schema: the effective YAML validates again with no diagnostics", "[simulation][unit]")
{
    for (const std::string_view text : { example_schema, all_types_schema })
    {
        const parameter_schema schema = parsed(text);
        for (const std::string_view block : { "", "gain: 2\nnoise: { sigma: 0.5 }", "target_speed: 3\npid: { kp: 1 }" })
        {
            INFO(block);
            const parameter_validation first = validate_parameters(schema, block, "p");
            if (!first.diagnostics.empty())
            {
                continue; // a block for the other schema
            }
            const parameter_validation again = validate_parameters(schema, first.effective_yaml, "p");
            CHECK(again.diagnostics.empty());
            CHECK(again.effective_yaml == first.effective_yaml);
        }
    }
}

TEST_CASE("parameter schema: validate_value checks one value as you type", "[simulation][unit]")
{
    const parameter_schema schema = parsed(all_types_schema);
    CHECK(validate_value(*schema.field("gain"), "2.5") == parameter_value{ 2.5 });
    CHECK(validate_value(*schema.field("count"), "4") == parameter_value{ std::int64_t{ 4 } });
    CHECK(validate_value(*schema.field("enabled"), "false") == parameter_value{ false });
    CHECK(validate_value(*schema.field("label"), "rear") == parameter_value{ std::string{ "rear" } });
    CHECK(validate_value(*schema.field("mode"), "precise") == parameter_value{ std::string{ "precise" } });
    CHECK(validate_value(*schema.field("offset"), "[1, 2, 3]") == parameter_value{ std::array{ 1.0, 2.0, 3.0 } });
    CHECK(
        validate_value(*schema.field("rings"), "[1, 3]") ==
        parameter_value{ std::vector<parameter_scalar>{ std::int64_t{ 1 }, std::int64_t{ 3 } } });

    const result<parameter_value> high = validate_value(*schema.field("gain"), "11");
    REQUIRE_FALSE(high.has_value());
    CHECK(high.error().domain == error_domain::parse);
    CHECK(high.error().message == "11 is above the maximum 10");
    CHECK_FALSE(validate_value(*schema.field("mode"), "slow").has_value());
    CHECK_FALSE(validate_value(*schema.field("noise"), "{}").has_value());
    CHECK_FALSE(validate_value(*schema.field("offset"), "[1, 2").has_value());

    // Values as YAML, for forms
    CHECK(to_yaml(parameter_value{ 0.5 }) == "0.5");
    CHECK(to_yaml(parameter_value{ std::array{ 0.0, -1.0, 2.5 } }) == "[0, -1, 2.5]");
    CHECK(
        to_yaml(parameter_value{ std::vector<parameter_scalar>{ std::string{ "car" }, std::string{ "a: b" } } }) ==
        "[car, \"a: b\"]");
    CHECK(to_string(parameter_type::enumeration) == "enum");
    CHECK(parameter_type_from_string("vector3") == parameter_type::vector3);
    CHECK_FALSE(parameter_type_from_string("float").has_value());
}
