#ifndef AVIS_SIMULATION_PARAMETER_SCHEMA_H
#define AVIS_SIMULATION_PARAMETER_SCHEMA_H

// Parameter schemas (docs/design/05a-driver-host.md §4, 02a §4.2): the YAML subset in which a driving model or a
// sensor model describes its parameters, and the validation of a parameter block against it. The Workbench validates
// as you type and generates forms from the fields; the Driver Host and the World validate at load with the same rules.
// No yaml-cpp here: schemas and parameter blocks are YAML text.

#include "avis/error.h"
#include "avis/simulation/diagnostic.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace avis::simulation
{
    enum class parameter_type : std::uint8_t
    {
        number,
        integer,
        boolean,
        text,
        enumeration, // `enum` in a schema
        vector3,
        map,
        list
    };

    // The type's name in a schema: "number", …, "enum", "vector3", "map", "list"
    std::string_view to_string(parameter_type type) noexcept;

    // nullopt for an unknown name
    std::optional<parameter_type> parameter_type_from_string(std::string_view name) noexcept;

    // A value of a list (lists hold one scalar type: number, integer, boolean or text)
    using parameter_scalar = std::variant<double, std::int64_t, bool, std::string>;

    // A value of a field that isn't a map: number (double), integer, boolean, text or enum (std::string), vector3, list
    using parameter_value =
        std::variant<double, std::int64_t, bool, std::string, std::array<double, 3>, std::vector<parameter_scalar>>;

    // The value as YAML text (flow style), as a parameter block would write it
    std::string to_yaml(const parameter_value& value);

    struct parameter_field
    {
        std::string name;
        parameter_type type = parameter_type::number;

        // Every field but a map has one. default_yaml is the default as the schema writes it (flow style), which
        // validation fills in for a missing field.
        std::optional<parameter_value> default_value;
        std::string default_yaml;

        // A number, an integer and each component of a vector3 lie within them; a list's length does
        std::optional<double> minimum;
        std::optional<double> maximum;

        std::vector<std::string> values; // an enum's values, in order
        std::optional<parameter_type> items; // a list's item type
        std::string unit; // for display, "m/s"
        std::string description;

        std::vector<parameter_field> fields; // a map's fields, in the schema's order

        // The field of a map by name, or nullptr
        const parameter_field* field(std::string_view field_name) const noexcept;

        bool operator==(const parameter_field&) const = default;
    };

    struct parameter_schema
    {
        std::vector<parameter_field> fields; // in the schema's order

        const parameter_field* field(std::string_view name) const noexcept;

        // The field at a dotted path ("pid.kp"), or nullptr
        const parameter_field* find(std::string_view path) const noexcept;

        bool operator==(const parameter_schema&) const = default;
    };

    // Parses a schema (avis_parameters: 1). A field needs a known type; every field but a map a default of its type
    // and within its range; an enum its values (the default among them), a list its item type (number, integer,
    // boolean or text), a map its fields and no default. minimum and maximum apply to numbers, integers, vector3s and
    // lists only, and minimum <= maximum; values only to enums, items only to lists, fields only to maps. An unknown
    // attribute is an error too, since a schema is written with its model and tested with it (05a §4).
    //
    // A malformed schema fails with error_domain::parse and a message that starts with the field's path:
    // "pid.kp.default: '0.5x' isn't a number".
    result<parameter_schema> parse_parameter_schema(std::string_view yaml_text);

    struct parameter_validation
    {
        // Errors for a wrong type, a value out of range, an unknown enum value or a list of the wrong length; warnings
        // for unknown keys. Paths are base_path.<field path>; there's no location (the block is YAML text).
        std::vector<diagnostic> diagnostics;

        // The block with every missing field filled with its default, as YAML text: the schema's fields in its order,
        // then unknown keys untouched, maps in block style. What the model gets, and the Workbench as
        // effective_parameters (05a §4). Values given keep their text.
        std::string effective_yaml;
    };

    // Validates a parameter block (a map, or empty for none) against the schema
    parameter_validation validate_parameters(
        const parameter_schema& schema, std::string_view parameters_yaml, std::string_view base_path);

    // Checks one value as you type: a scalar, or a flow list for a vector3 or a list ("[1, 2, 3]"). Fails with
    // error_domain::parse and the reason ("must be a number", "45 is above the maximum 40"); a map field has no single
    // value and always fails.
    result<parameter_value> validate_value(const parameter_field& field, std::string_view yaml);
} // namespace avis::simulation

#endif
