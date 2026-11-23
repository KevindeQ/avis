// AVIS_CLASS_TABLE_GENERATOR: writes the C++ class table from data/world/class_table.yaml at build time
// (docs/tasks/16-geo-and-world-assets.md §16.3), so C++ and the world builder (avis_world.class_table) read one source.
// It checks the file as avis_world.class_table does and fails the build when the file is wrong.
//
//   AVIS_CLASS_TABLE_GENERATOR <class_table.yaml> <class_table_data.inc>

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <format>
#include <fstream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    constexpr std::string_view groups[]{ "driving_surface", "other_ground", "structure", "street_furniture",
                                         "vegetation",      "movable",      "fallback" };

    constexpr std::string_view required_keys[]{ "id",
                                                "name",
                                                "group",
                                                "ground",
                                                "drivable",
                                                "movable",
                                                "default_friction",
                                                "default_rolling_resistance",
                                                "default_reflectivity" };

    struct entry
    {
        int id = 0;
        std::string name;
        std::string group;
        bool ground = false;
        bool drivable = false;
        bool movable = false;
        std::optional<double> default_friction;
        std::optional<double> default_rolling_resistance;
        double default_reflectivity = 0.0;
    };

    struct table_error : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };

    bool is_snake_case(const std::string_view name)
    {
        return !name.empty() &&
               std::ranges::all_of(
                   name, [](const char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; }) &&
               std::ranges::any_of(name, [](const char c) { return c != '_'; });
    }

    template<typename T>
    T scalar(const YAML::Node& node, const std::string& where, const std::string_view what)
    {
        if (!node.IsScalar())
        {
            throw table_error{ std::format("{}: {} must be a scalar", where, what) };
        }
        try
        {
            return node.as<T>();
        }
        catch (const YAML::BadConversion&)
        {
            throw table_error{ std::format("{}: '{}' isn't a valid {}", where, node.Scalar(), what) };
        }
    }

    bool flag(const YAML::Node& node, const std::string& where, const std::string_view name)
    {
        const std::string& text = node.IsScalar() ? node.Scalar() : std::string{};
        if (text != "true" && text != "false")
        {
            throw table_error{ std::format("{}: {} must be true or false", where, name) };
        }
        return text == "true";
    }

    std::optional<double> optional_number(const YAML::Node& node, const std::string& where, const std::string_view name)
    {
        if (node.IsNull())
        {
            return std::nullopt;
        }
        return scalar<double>(node, where, name);
    }

    entry read_entry(const YAML::Node& node, const std::string& where)
    {
        if (!node.IsMap())
        {
            throw table_error{ std::format("{}: expected a mapping", where) };
        }
        for (const std::string_view key : required_keys)
        {
            if (!node[std::string{ key }])
            {
                throw table_error{ std::format("{}: missing {}", where, key) };
            }
        }
        for (const auto& item : node)
        {
            const std::string key = item.first.as<std::string>();
            if (std::ranges::find(required_keys, key) == std::end(required_keys))
            {
                throw table_error{ std::format("{}: unknown key {}", where, key) };
            }
        }

        entry result;
        result.id = scalar<int>(node["id"], where, "id");
        result.name = scalar<std::string>(node["name"], where, "name");
        result.group = scalar<std::string>(node["group"], where, "group");
        result.ground = flag(node["ground"], where, "ground");
        result.drivable = flag(node["drivable"], where, "drivable");
        result.movable = flag(node["movable"], where, "movable");
        result.default_friction = optional_number(node["default_friction"], where, "default_friction");
        result.default_rolling_resistance =
            optional_number(node["default_rolling_resistance"], where, "default_rolling_resistance");
        result.default_reflectivity = scalar<double>(node["default_reflectivity"], where, "default_reflectivity");

        // The checks of avis_world.class_table._check_class
        if (result.id < 0 || result.id > 255)
        {
            throw table_error{ std::format("{}: id must be a u8", where) };
        }
        if (!is_snake_case(result.name))
        {
            throw table_error{ std::format("{}: name must be snake_case", where) };
        }
        if (std::ranges::find(groups, result.group) == std::end(groups))
        {
            throw table_error{ std::format("{}: unknown group '{}'", where, result.group) };
        }
        if (result.drivable && !result.ground)
        {
            throw table_error{ std::format("{}: a drivable class must be ground", where) };
        }
        if (result.movable && (result.ground || result.group != "movable"))
        {
            throw table_error{ std::format("{}: a movable class is in the movable group and isn't ground", where) };
        }
        if (result.ground && (!result.default_friction || !result.default_rolling_resistance))
        {
            throw table_error{ std::format(
                "{}: a ground class needs a default friction and rolling resistance", where) };
        }
        if (!(result.default_reflectivity >= 0.0 && result.default_reflectivity <= 1.0))
        {
            throw table_error{ std::format("{}: default_reflectivity must be in [0, 1]", where) };
        }
        return result;
    }

    // Shortest round-trip form, always with a decimal point or exponent so it reads as a double
    std::string number(const double value)
    {
        std::string text = std::format("{}", value);
        if (text.find_first_of(".eEn") == std::string::npos)
        {
            text += ".0";
        }
        return text;
    }

    std::string optional_literal(const std::optional<double>& value)
    {
        return value ? number(*value) : std::string{ "std::nullopt" };
    }

    std::string generate(const std::string& path)
    {
        const YAML::Node document = YAML::LoadFile(path);
        if (!document.IsMap())
        {
            throw table_error{ std::format("{}: expected a mapping at the top level", path) };
        }
        for (const std::string_view key : { "version", "slope_limit_deg", "classes" })
        {
            if (!document[std::string{ key }])
            {
                throw table_error{ std::format("{}: missing key '{}'", path, key) };
            }
        }
        const int version = scalar<int>(document["version"], path, "version");
        if (version < 1)
        {
            throw table_error{ std::format("{}: version must be a positive integer", path) };
        }
        const double slope_limit_deg = scalar<double>(document["slope_limit_deg"], path, "slope_limit_deg");
        if (!(slope_limit_deg > 0.0 && slope_limit_deg < 90.0))
        {
            throw table_error{ std::format("{}: slope_limit_deg must be in (0, 90)", path) };
        }
        const YAML::Node classes = document["classes"];
        if (!classes.IsSequence())
        {
            throw table_error{ std::format("{}: classes must be a sequence", path) };
        }

        std::vector<entry> entries;
        std::set<int> ids;
        std::set<std::string> names;
        for (std::size_t index = 0; index < classes.size(); ++index)
        {
            const std::string where = std::format("{}: classes[{}]", path, index);
            entry read = read_entry(classes[index], where);
            if (!ids.insert(read.id).second)
            {
                throw table_error{ std::format("{}: class id {} is used twice", where, read.id) };
            }
            if (!names.insert(read.name).second)
            {
                throw table_error{ std::format("{}: class name '{}' is used twice", where, read.name) };
            }
            entries.push_back(std::move(read));
        }
        std::ranges::sort(entries, {}, &entry::id);

        std::string out = std::format(
            "// Generated from data/world/class_table.yaml by AVIS_CLASS_TABLE_GENERATOR\n"
            "// (lib/avis/world_asset/class_table_generator.cpp). Don't edit: edit the YAML.\n\n"
            "constexpr std::uint32_t class_table_version = {};\n"
            "constexpr double class_table_slope_limit_deg = {};\n\n"
            "constexpr std::array<class_info, {}> class_table_classes{{ {{\n",
            version,
            number(slope_limit_deg),
            entries.size());
        for (const entry& e : entries)
        {
            out += std::format(
                "    {{ {}, \"{}\", class_group::{}, {}, {}, {}, {}, {}, {} }},\n",
                e.id,
                e.name,
                e.group,
                e.ground,
                e.drivable,
                e.movable,
                optional_literal(e.default_friction),
                optional_literal(e.default_rolling_resistance),
                number(e.default_reflectivity));
        }
        out += "} };\n";
        return out;
    }
} // namespace

int main(const int argc, char** argv)
{
    if (argc != 3)
    {
        std::fputs("usage: AVIS_CLASS_TABLE_GENERATOR <class_table.yaml> <class_table_data.inc>\n", stderr);
        return 2;
    }
    try
    {
        const std::string text = generate(argv[1]);
        std::ofstream file{ argv[2], std::ios::binary | std::ios::trunc };
        file << text;
        if (!file.flush())
        {
            std::fprintf(stderr, "error: could not write %s\n", argv[2]);
            return 1;
        }
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 1;
    }
    return 0;
}
