// Parameter schemas (docs/design/05a-driver-host.md §4, docs/tasks/15-scenario.md §15.7)

#include "avis/simulation/parameter_schema.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <expected>
#include <format>
#include <initializer_list>
#include <set>
#include <system_error>
#include <utility>

namespace avis::simulation
{
    namespace
    {
        using check_result = std::expected<parameter_value, std::string>;

        constexpr std::array<std::pair<parameter_type, std::string_view>, 8> type_names{ {
            { parameter_type::number, "number" },
            { parameter_type::integer, "integer" },
            { parameter_type::boolean, "boolean" },
            { parameter_type::text, "text" },
            { parameter_type::enumeration, "enum" },
            { parameter_type::vector3, "vector3" },
            { parameter_type::map, "map" },
            { parameter_type::list, "list" },
        } };

        std::string join(const std::string_view path, const std::string_view key)
        {
            return path.empty() ? std::string{ key } : std::format("{}.{}", path, key);
        }

        avis::error parse_error(std::string message)
        {
            return avis::error{ .domain = error_domain::parse, .code = 0, .message = std::move(message) };
        }

        std::string emit(const YAML::Node& node)
        {
            YAML::Emitter out;
            out.SetIndent(2);
            out << node;
            return out.c_str();
        }

        // Maps in block style and lists in flow style, recursively
        void to_effective_style(YAML::Node node)
        {
            if (node.IsMap())
            {
                node.SetStyle(YAML::EmitterStyle::Block);
                for (auto entry : node)
                {
                    to_effective_style(entry.second);
                }
            }
            else if (node.IsSequence())
            {
                node.SetStyle(YAML::EmitterStyle::Flow);
            }
        }

        // The value of key in a map, without inserting it
        std::optional<YAML::Node> find_key(const YAML::Node& map, const std::string_view key)
        {
            for (const auto& entry : map)
            {
                if (entry.first.IsScalar() && entry.first.Scalar() == key)
                {
                    return entry.second;
                }
            }
            return std::nullopt;
        }

        std::string number_text(const double value)
        {
            return std::format("{}", value);
        }

        // --- Values ---

        std::optional<double> to_number(const std::string& text) noexcept
        {
            double value = 0.0;
            const char* last = text.data() + text.size();
            const auto [end, code] = std::from_chars(text.data(), last, value, std::chars_format::general);
            if (text.empty() || code != std::errc{} || end != last || !std::isfinite(value))
            {
                return std::nullopt;
            }
            return value;
        }

        std::expected<double, std::string> in_range(const parameter_field& field, const double value)
        {
            if (field.minimum && value < *field.minimum)
            {
                return std::unexpected{ std::format(
                    "{} is below the minimum {}", number_text(value), number_text(*field.minimum)) };
            }
            if (field.maximum && value > *field.maximum)
            {
                return std::unexpected{ std::format(
                    "{} is above the maximum {}", number_text(value), number_text(*field.maximum)) };
            }
            return value;
        }

        std::expected<double, std::string> number_of(const YAML::Node& node)
        {
            if (!node.IsScalar())
            {
                return std::unexpected{ std::string{ "must be a number" } };
            }
            if (const std::optional<double> value = to_number(node.Scalar()))
            {
                return *value;
            }
            return std::unexpected{ std::format("'{}' isn't a number", node.Scalar()) };
        }

        std::expected<std::int64_t, std::string> integer_of(const YAML::Node& node)
        {
            if (!node.IsScalar())
            {
                return std::unexpected{ std::string{ "must be a whole number" } };
            }
            const std::string& text = node.Scalar();
            std::int64_t value = 0;
            const char* last = text.data() + text.size();
            const auto [end, code] = std::from_chars(text.data(), last, value);
            if (text.empty() || code != std::errc{} || end != last)
            {
                return std::unexpected{ code == std::errc::result_out_of_range ?
                                            std::format("'{}' is out of range", text) :
                                            std::format("'{}' isn't a whole number", text) };
            }
            return value;
        }

        std::expected<bool, std::string> boolean_of(const YAML::Node& node)
        {
            bool value = false;
            if (node.IsScalar() && YAML::convert<bool>::decode(node, value))
            {
                return value;
            }
            return std::unexpected{ std::string{ "must be true or false" } };
        }

        std::expected<std::string, std::string> text_of(const YAML::Node& node)
        {
            if (!node.IsScalar())
            {
                return std::unexpected{ std::string{ "must be text" } };
            }
            return node.Scalar();
        }

        // A scalar of a list
        std::expected<parameter_scalar, std::string> scalar_of(const parameter_type type, const YAML::Node& node)
        {
            switch (type)
            {
            case parameter_type::number:
                return number_of(node);
            case parameter_type::integer:
                return integer_of(node);
            case parameter_type::boolean:
                return boolean_of(node);
            default:
                return text_of(node);
            }
        }

        std::string values_list(const std::vector<std::string>& values)
        {
            std::string text;
            for (const std::string& value : values)
            {
                text += text.empty() ? "" : ", ";
                text += value;
            }
            return text;
        }

        // The value of a field that isn't a map, checked against its type, range and values
        check_result check(const parameter_field& field, const YAML::Node& node)
        {
            switch (field.type)
            {
            case parameter_type::number:
                return number_of(node).and_then([&](const double v) { return in_range(field, v); });
            case parameter_type::integer:
                return integer_of(node).and_then(
                    [&](const std::int64_t v) -> check_result
                    {
                        if (auto ok = in_range(field, static_cast<double>(v)); !ok)
                        {
                            return std::unexpected{ std::move(ok.error()) };
                        }
                        return v;
                    });
            case parameter_type::boolean:
                return boolean_of(node);
            case parameter_type::text:
                return text_of(node);
            case parameter_type::enumeration:
                return text_of(node).and_then(
                    [&](std::string v) -> check_result
                    {
                        if (std::ranges::find(field.values, v) == field.values.end())
                        {
                            return std::unexpected{ std::format("'{}' isn't one of {}", v, values_list(field.values)) };
                        }
                        return v;
                    });
            case parameter_type::vector3:
                {
                    if (!node.IsSequence() || node.size() != 3)
                    {
                        return std::unexpected{ std::string{ "must be a list of 3 numbers: [x, y, z]" } };
                    }
                    std::array<double, 3> v{};
                    for (std::size_t i = 0; i < 3; ++i)
                    {
                        const auto component =
                            number_of(node[i]).and_then([&](const double c) { return in_range(field, c); });
                        if (!component)
                        {
                            return std::unexpected{ std::format("[{}] {}", i, component.error()) };
                        }
                        v[i] = *component;
                    }
                    return v;
                }
            case parameter_type::list:
                {
                    if (!node.IsSequence())
                    {
                        return std::unexpected{ std::format("must be a list of {}", to_string(*field.items)) };
                    }
                    const std::size_t size = node.size();
                    if (field.minimum && static_cast<double>(size) < *field.minimum)
                    {
                        return std::unexpected{ std::format(
                            "has {} items; at least {} are needed", size, number_text(*field.minimum)) };
                    }
                    if (field.maximum && static_cast<double>(size) > *field.maximum)
                    {
                        return std::unexpected{ std::format(
                            "has {} items; at most {} are allowed", size, number_text(*field.maximum)) };
                    }
                    std::vector<parameter_scalar> v;
                    for (std::size_t i = 0; i < size; ++i)
                    {
                        auto item = scalar_of(*field.items, node[i]);
                        if (!item)
                        {
                            return std::unexpected{ std::format("[{}] {}", i, item.error()) };
                        }
                        v.push_back(std::move(*item));
                    }
                    return v;
                }
            case parameter_type::map:
                break;
            }
            return std::unexpected{ std::string{ "is a map, which has no single value" } };
        }

        // --- Schemas ---

        class schema_parser
        {
        public:
            std::optional<avis::error> failure;

            void fail(const std::string_view path, const std::string_view message)
            {
                if (!failure)
                {
                    failure = parse_error(path.empty() ? std::string{ message } : std::format("{}: {}", path, message));
                }
            }

            std::vector<parameter_field> fields(const YAML::Node& node, const std::string& path)
            {
                std::vector<parameter_field> result;
                if (!node.IsMap())
                {
                    fail(join(path, "fields"), "must be a map from field names to fields");
                    return result;
                }
                for (const auto& entry : node)
                {
                    const std::string name = entry.first.IsScalar() ? entry.first.Scalar() : std::string{};
                    const std::string field_path = join(path, name);
                    if (name.empty() || name.find('.') != std::string::npos)
                    {
                        fail(field_path, "a field name must be non-empty text without '.'");
                        return result;
                    }
                    result.push_back(field(name, entry.second, field_path));
                    if (failure)
                    {
                        return result;
                    }
                }
                return result;
            }

        private:
            parameter_field field(const std::string& name, const YAML::Node& node, const std::string& path)
            {
                parameter_field f{ .name = name };
                if (!node.IsMap())
                {
                    fail(path, "must be a map with at least a type");
                    return f;
                }
                for (const auto& entry : node)
                {
                    const std::string key = entry.first.IsScalar() ? entry.first.Scalar() : std::string{};
                    constexpr std::array<std::string_view, 9> known{ "type",    "default",     "minimum",
                                                                     "maximum", "values",      "items",
                                                                     "unit",    "description", "fields" };
                    if (std::ranges::find(known, key) == known.end())
                    {
                        fail(join(path, key), "isn't an attribute of a field");
                        return f;
                    }
                }

                const std::optional<YAML::Node> type = find_key(node, "type");
                if (!type)
                {
                    fail(join(path, "type"), "is missing");
                    return f;
                }
                const std::optional<parameter_type> parsed_type =
                    type->IsScalar() ? parameter_type_from_string(type->Scalar()) : std::nullopt;
                if (!parsed_type)
                {
                    fail(
                        join(path, "type"),
                        std::format(
                            "'{}' isn't a type: number, integer, boolean, text, enum, vector3, map or list",
                            type->IsScalar() ? type->Scalar() : emit(*type)));
                    return f;
                }
                f.type = *parsed_type;

                const auto only_for = [&](const std::string_view key, const bool allowed, const std::string_view types)
                {
                    if (!allowed && find_key(node, key))
                    {
                        fail(join(path, key), std::format("is only for {}", types));
                    }
                };
                const bool ranged = f.type == parameter_type::number || f.type == parameter_type::integer ||
                                    f.type == parameter_type::vector3 || f.type == parameter_type::list;
                only_for("minimum", ranged, "number, integer, vector3 and list fields");
                only_for("maximum", ranged, "number, integer, vector3 and list fields");
                only_for("values", f.type == parameter_type::enumeration, "enum fields");
                only_for("items", f.type == parameter_type::list, "list fields");
                only_for("fields", f.type == parameter_type::map, "map fields");
                if (f.type == parameter_type::map && find_key(node, "default"))
                {
                    fail(join(path, "default"), "a map has no default; its fields have theirs");
                }
                if (failure)
                {
                    return f;
                }

                for (const auto [key, target] :
                     { std::pair{ "minimum", &f.minimum }, std::pair{ "maximum", &f.maximum } })
                {
                    if (const auto value = find_key(node, key))
                    {
                        const auto number = number_of(*value);
                        if (!number)
                        {
                            fail(join(path, key), number.error());
                            return f;
                        }
                        *target = *number;
                    }
                }
                if (f.minimum && f.maximum && *f.minimum > *f.maximum)
                {
                    fail(
                        join(path, "minimum"),
                        std::format("{} is above the maximum {}", number_text(*f.minimum), number_text(*f.maximum)));
                    return f;
                }

                for (const auto [key, target] :
                     { std::pair{ "unit", &f.unit }, std::pair{ "description", &f.description } })
                {
                    if (const auto value = find_key(node, key))
                    {
                        const auto text = text_of(*value);
                        if (!text)
                        {
                            fail(join(path, key), text.error());
                            return f;
                        }
                        *target = *text;
                    }
                }

                if (f.type == parameter_type::enumeration && !enum_values(f, node, path))
                {
                    return f;
                }
                if (f.type == parameter_type::list && !list_items(f, node, path))
                {
                    return f;
                }
                if (f.type == parameter_type::map)
                {
                    const std::optional<YAML::Node> fields_node = find_key(node, "fields");
                    if (!fields_node)
                    {
                        fail(join(path, "fields"), "is missing; a map field has fields");
                        return f;
                    }
                    f.fields = fields(*fields_node, path);
                    return f;
                }

                const std::optional<YAML::Node> default_node = find_key(node, "default");
                if (!default_node)
                {
                    fail(join(path, "default"), "is missing; every field but a map has a default");
                    return f;
                }
                check_result value = check(f, *default_node);
                if (!value)
                {
                    fail(join(path, "default"), value.error());
                    return f;
                }
                f.default_value = std::move(*value);
                YAML::Node flow = YAML::Clone(*default_node);
                if (flow.IsSequence())
                {
                    flow.SetStyle(YAML::EmitterStyle::Flow);
                }
                f.default_yaml = emit(flow);
                return f;
            }

            bool enum_values(parameter_field& f, const YAML::Node& node, const std::string& path)
            {
                const std::string values_path = join(path, "values");
                const std::optional<YAML::Node> values = find_key(node, "values");
                if (!values)
                {
                    fail(values_path, "is missing; an enum field lists its values");
                    return false;
                }
                if (!values->IsSequence() || values->size() == 0)
                {
                    fail(values_path, "must be a list of at least one name");
                    return false;
                }
                for (std::size_t i = 0; i < values->size(); ++i)
                {
                    const auto text = text_of((*values)[i]);
                    if (!text || text->empty())
                    {
                        fail(std::format("{}[{}]", values_path, i), "must be a name");
                        return false;
                    }
                    if (std::ranges::find(f.values, *text) != f.values.end())
                    {
                        fail(std::format("{}[{}]", values_path, i), std::format("'{}' is listed twice", *text));
                        return false;
                    }
                    f.values.push_back(*text);
                }
                return true;
            }

            bool list_items(parameter_field& f, const YAML::Node& node, const std::string& path)
            {
                const std::string items_path = join(path, "items");
                const std::optional<YAML::Node> items = find_key(node, "items");
                if (!items)
                {
                    fail(items_path, "is missing; a list field names its item type");
                    return false;
                }
                const std::optional<parameter_type> type =
                    items->IsScalar() ? parameter_type_from_string(items->Scalar()) : std::nullopt;
                if (!type || (*type != parameter_type::number && *type != parameter_type::integer &&
                              *type != parameter_type::boolean && *type != parameter_type::text))
                {
                    fail(items_path, "must be a scalar type: number, integer, boolean or text");
                    return false;
                }
                f.items = *type;
                return true;
            }
        };

        // --- Validation ---

        class parameters_checker
        {
        public:
            std::vector<diagnostic> diagnostics;

            // The effective map of fields for input (a map), at path
            YAML::Node
                fill(const std::vector<parameter_field>& fields, const YAML::Node& input, const std::string& path)
            {
                YAML::Node out{ YAML::NodeType::Map };
                for (const parameter_field& field : fields)
                {
                    const std::string field_path = join(path, field.name);
                    const std::optional<YAML::Node> given = input.IsMap() ? find_key(input, field.name) : std::nullopt;
                    if (field.type == parameter_type::map)
                    {
                        if (given && !given->IsMap() && !given->IsNull())
                        {
                            error(field_path, "must be a map");
                            out.force_insert(field.name, YAML::Clone(*given));
                            continue;
                        }
                        const YAML::Node inner = given && given->IsMap() ? *given : YAML::Node{ YAML::NodeType::Map };
                        out.force_insert(field.name, fill(field.fields, inner, field_path));
                        continue;
                    }
                    if (!given)
                    {
                        out.force_insert(field.name, YAML::Load(field.default_yaml));
                        continue;
                    }
                    if (const check_result value = check(field, *given); !value)
                    {
                        error(field_path, value.error());
                    }
                    out.force_insert(field.name, YAML::Clone(*given));
                }

                if (input.IsMap())
                {
                    for (const auto& entry : input)
                    {
                        const bool known =
                            entry.first.IsScalar() &&
                            std::ranges::any_of(
                                fields, [&](const parameter_field& f) { return f.name == entry.first.Scalar(); });
                        if (!known)
                        {
                            diagnostics.push_back(
                                diagnostic{
                                    diagnostic_severity::warning,
                                    join(path, entry.first.IsScalar() ? entry.first.Scalar() : emit(entry.first)),
                                    "unknown parameter, passed on as it is",
                                    std::nullopt });
                            out.force_insert(YAML::Clone(entry.first), YAML::Clone(entry.second));
                        }
                    }
                }
                return out;
            }

            void error(const std::string& path, std::string message)
            {
                diagnostics.push_back(diagnostic{ diagnostic_severity::error, path, std::move(message), std::nullopt });
            }
        };

        YAML::Node node_of(const parameter_scalar& value)
        {
            return std::visit(
                [](const auto& v) -> YAML::Node
                {
                    using T = std::decay_t<decltype(v)>;
                    if constexpr (std::is_same_v<T, double>)
                    {
                        return YAML::Node{ number_text(v) };
                    }
                    else if constexpr (std::is_same_v<T, std::int64_t>)
                    {
                        return YAML::Node{ std::to_string(v) };
                    }
                    else if constexpr (std::is_same_v<T, bool>)
                    {
                        return YAML::Node{ std::string{ v ? "true" : "false" } };
                    }
                    else
                    {
                        return YAML::Node{ v };
                    }
                },
                value);
        }
    } // namespace

    std::string_view to_string(const parameter_type type) noexcept
    {
        for (const auto& [value, name] : type_names)
        {
            if (value == type)
            {
                return name;
            }
        }
        return "unknown";
    }

    std::optional<parameter_type> parameter_type_from_string(const std::string_view name) noexcept
    {
        for (const auto& [value, type_name] : type_names)
        {
            if (type_name == name)
            {
                return value;
            }
        }
        return std::nullopt;
    }

    std::string to_yaml(const parameter_value& value)
    {
        YAML::Node node = std::visit(
            [](const auto& v) -> YAML::Node
            {
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, std::array<double, 3>>)
                {
                    YAML::Node list{ YAML::NodeType::Sequence };
                    for (const double c : v)
                    {
                        list.push_back(number_text(c));
                    }
                    return list;
                }
                else if constexpr (std::is_same_v<T, std::vector<parameter_scalar>>)
                {
                    YAML::Node list{ YAML::NodeType::Sequence };
                    for (const parameter_scalar& item : v)
                    {
                        list.push_back(node_of(item));
                    }
                    return list;
                }
                else
                {
                    return node_of(parameter_scalar{ v });
                }
            },
            value);
        if (node.IsSequence())
        {
            node.SetStyle(YAML::EmitterStyle::Flow);
        }
        return emit(node);
    }

    const parameter_field* parameter_field::field(const std::string_view field_name) const noexcept
    {
        const auto found = std::ranges::find(fields, field_name, &parameter_field::name);
        return found == fields.end() ? nullptr : &*found;
    }

    const parameter_field* parameter_schema::field(const std::string_view name) const noexcept
    {
        const auto found = std::ranges::find(fields, name, &parameter_field::name);
        return found == fields.end() ? nullptr : &*found;
    }

    const parameter_field* parameter_schema::find(std::string_view path) const noexcept
    {
        const std::vector<parameter_field>* level = &fields;
        const parameter_field* found = nullptr;
        while (!path.empty())
        {
            const std::size_t dot = path.find('.');
            const std::string_view name = path.substr(0, dot);
            const auto it = std::ranges::find(*level, name, &parameter_field::name);
            if (it == level->end())
            {
                return nullptr;
            }
            found = &*it;
            if (dot == std::string_view::npos)
            {
                break;
            }
            level = &found->fields;
            path = path.substr(dot + 1);
        }
        return found;
    }

    result<parameter_schema> parse_parameter_schema(const std::string_view yaml_text)
    {
        try
        {
            const YAML::Node root = YAML::Load(std::string{ yaml_text });
            if (!root.IsMap())
            {
                return std::unexpected{ parse_error(
                    "a parameter schema is a map that starts with avis_parameters: 1") };
            }
            schema_parser parser;
            for (const auto& entry : root)
            {
                const std::string key = entry.first.IsScalar() ? entry.first.Scalar() : std::string{};
                if (key != "avis_parameters" && key != "fields")
                {
                    parser.fail(key, "isn't a key of a parameter schema (avis_parameters, fields)");
                }
            }
            const std::optional<YAML::Node> version = find_key(root, "avis_parameters");
            if (!version)
            {
                parser.fail("avis_parameters", "is missing; a parameter schema starts with avis_parameters: 1");
            }
            else if (!version->IsScalar() || version->Scalar() != "1")
            {
                parser.fail(
                    "avis_parameters",
                    std::format(
                        "version {} isn't known; this build reads avis_parameters: 1",
                        version->IsScalar() ? version->Scalar() : emit(*version)));
            }
            parameter_schema schema;
            if (!parser.failure)
            {
                if (const std::optional<YAML::Node> fields = find_key(root, "fields"); fields && !fields->IsNull())
                {
                    schema.fields = parser.fields(*fields, "");
                }
            }
            if (parser.failure)
            {
                return std::unexpected{ std::move(*parser.failure) };
            }
            return schema;
        }
        catch (const YAML::Exception& e)
        {
            return std::unexpected{ parse_error(std::format("YAML syntax error: {}", e.msg)) };
        }
    }

    parameter_validation validate_parameters(
        const parameter_schema& schema, const std::string_view parameters_yaml, const std::string_view base_path)
    {
        parameter_validation validation;
        YAML::Node input;
        try
        {
            input = YAML::Load(std::string{ parameters_yaml });
        }
        catch (const YAML::Exception& e)
        {
            validation.diagnostics.push_back(
                diagnostic{ diagnostic_severity::error,
                            std::string{ base_path },
                            std::format("YAML syntax error: {}", e.msg),
                            std::nullopt });
            validation.effective_yaml = parameters_yaml;
            return validation;
        }
        if (!input.IsDefined() || input.IsNull())
        {
            input = YAML::Node{ YAML::NodeType::Map };
        }
        if (!input.IsMap())
        {
            validation.diagnostics.push_back(
                diagnostic{ diagnostic_severity::error,
                            std::string{ base_path },
                            "must be a map of parameters",
                            std::nullopt });
            validation.effective_yaml = parameters_yaml;
            return validation;
        }

        parameters_checker checker;
        YAML::Node effective = checker.fill(schema.fields, input, std::string{ base_path });
        to_effective_style(effective);
        validation.diagnostics = std::move(checker.diagnostics);
        validation.effective_yaml = effective.size() == 0 ? std::string{ "{}" } : emit(effective);
        return validation;
    }

    result<parameter_value> validate_value(const parameter_field& field, const std::string_view yaml)
    {
        try
        {
            check_result value = check(field, YAML::Load(std::string{ yaml }));
            if (!value)
            {
                return std::unexpected{ parse_error(std::move(value.error())) };
            }
            return std::move(*value);
        }
        catch (const YAML::Exception& e)
        {
            return std::unexpected{ parse_error(std::format("YAML syntax error: {}", e.msg)) };
        }
    }
} // namespace avis::simulation
