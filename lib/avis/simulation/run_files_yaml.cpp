// Loading run files from YAML (docs/design/04-scenario-and-dataset.md §1, §2.2–§2.5)

#include "avis/simulation/run_files_yaml.h"

#include "yaml_block.h"
#include "yaml_location.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <exception>
#include <format>
#include <functional>
#include <initializer_list>
#include <limits>
#include <system_error>
#include <type_traits>
#include <utility>

namespace avis::simulation
{
    namespace
    {
        std::string join(const std::string_view path, const std::string_view key)
        {
            if (path.empty())
            {
                return std::string{ key };
            }
            if (key.empty())
            {
                return std::string{ path };
            }
            return std::format("{}.{}", path, key);
        }

        std::string index_path(const std::string_view path, const std::size_t index)
        {
            return std::format("{}[{}]", path, index);
        }

        std::string emit(const YAML::Node& node)
        {
            YAML::Emitter out;
            out << node;
            return out.c_str();
        }

        // The names of an enumeration's values, for messages: "intensity, height, ring, label, uniform"
        template<typename T>
        std::string names_of()
        {
            std::string names;
            for (std::size_t i = 0;; ++i)
            {
                const std::string_view name = to_string(static_cast<T>(i));
                if (name == "unknown" || i > 64)
                {
                    break;
                }
                if (!names.empty())
                {
                    names += ", ";
                }
                names += name;
            }
            return names;
        }

        // Collects the diagnostics, locations and unknown keys of one file. Paths here are from the file's root;
        // diagnostics and locations get the role prefix.
        class reader
        {
        public:
            reader(
                const std::string_view source,
                const std::string_view role,
                std::vector<diagnostic>& diagnostics,
                path_locations& locations) :
                source_{ source },
                role_{ role },
                diagnostics_{ &diagnostics },
                locations_{ &locations }
            {}

            void set_unknown_keys(std::vector<unknown_key>* unknown_keys) noexcept
            {
                unknown_keys_ = unknown_keys;
            }

            std::string full_path(const std::string_view path) const
            {
                return join(role_, path);
            }

            source_location at(const YAML::Node& node) const
            {
                return detail::to_source_location(source_, node.Mark());
            }

            void record(const std::string_view path, const YAML::Node& node)
            {
                if (node.Mark().line >= 0)
                {
                    locations_->insert_or_assign(full_path(path), at(node));
                }
            }

            void error(const std::string_view path, const YAML::Node& node, std::string message)
            {
                add(diagnostic_severity::error, path, node, std::move(message));
            }

            void warning(const std::string_view path, const YAML::Node& node, std::string message)
            {
                add(diagnostic_severity::warning, path, node, std::move(message));
            }

            void unknown(const std::string_view path, const YAML::Node& key, const YAML::Node& value)
            {
                warning(path, key, "unknown key, kept as it is");
                record(path, key);
                if (unknown_keys_ != nullptr)
                {
                    unknown_keys_->push_back(unknown_key{ std::string{ path }, emit(value) });
                }
            }

            // --- Scalars ---

            // The text of a scalar; a null value is an error here
            std::optional<std::string> scalar(const std::string_view path, const YAML::Node& node, const char* what)
            {
                if (!node.IsScalar())
                {
                    error(path, node, std::format("must be {}", what));
                    return std::nullopt;
                }
                return node.Scalar();
            }

            // A string; a null value (key: or ~) is the empty string
            std::optional<std::string> string(const std::string_view path, const YAML::Node& node)
            {
                if (node.IsNull())
                {
                    return std::string{};
                }
                return scalar(path, node, "a string");
            }

            std::optional<bool> boolean(const std::string_view path, const YAML::Node& node)
            {
                if (node.IsScalar())
                {
                    bool value = false;
                    if (YAML::convert<bool>::decode(node, value))
                    {
                        return value;
                    }
                }
                error(path, node, "must be true or false");
                return std::nullopt;
            }

            template<typename Integer>
            std::optional<Integer> integer(const std::string_view path, const YAML::Node& node)
            {
                const char* what = std::is_signed_v<Integer> ? "a whole number" : "a whole number, not negative";
                const std::optional<std::string> text = scalar(path, node, what);
                if (!text)
                {
                    return std::nullopt;
                }
                Integer value{};
                const char* first = text->data();
                const char* last = text->data() + text->size();
                const auto [end, code] = std::from_chars(first, last, value);
                if (text->empty() || code != std::errc{} || end != last)
                {
                    error(
                        path,
                        node,
                        code == std::errc::result_out_of_range ? std::format("'{}' is out of range", *text) :
                                                                 std::format("'{}' isn't {}", *text, what));
                    return std::nullopt;
                }
                return value;
            }

            std::optional<double> number(const std::string_view path, const YAML::Node& node)
            {
                const std::optional<std::string> text = scalar(path, node, "a number");
                if (!text)
                {
                    return std::nullopt;
                }
                const std::optional<double> value = to_number(*text);
                if (!value)
                {
                    error(path, node, std::format("'{}' isn't a number", *text));
                }
                return value;
            }

            // A length that may be negative: a bare number of metres, or a distance literal with an optional '-'
            std::optional<double> length(const std::string_view path, const YAML::Node& node)
            {
                const std::optional<std::string> text = scalar(path, node, "a length");
                if (!text)
                {
                    return std::nullopt;
                }
                if (const std::optional<double> bare = to_number(*text))
                {
                    return bare;
                }
                const bool negative = text->starts_with('-');
                const result<double> distance =
                    parse_distance(negative ? std::string_view{ *text }.substr(1) : std::string_view{ *text });
                if (!distance)
                {
                    error(path, node, std::format("'{}' isn't a length (metres, or a literal such as 0.5m)", *text));
                    return std::nullopt;
                }
                return negative ? -*distance : *distance;
            }

            template<typename T>
            std::optional<T> literal(
                const std::string_view path,
                const YAML::Node& node,
                result<T> (*parse)(std::string_view),
                const char* what)
            {
                const std::optional<std::string> text = scalar(path, node, what);
                if (!text)
                {
                    return std::nullopt;
                }
                result<T> parsed = parse(*text);
                if (!parsed)
                {
                    error(path, node, std::move(parsed.error().message));
                    return std::nullopt;
                }
                return std::move(*parsed);
            }

            std::optional<simulation_duration> duration(const std::string_view path, const YAML::Node& node)
            {
                return literal<simulation_duration>(path, node, &parse_duration, "a duration such as 20ms");
            }

            std::optional<double> distance(const std::string_view path, const YAML::Node& node)
            {
                return literal<double>(path, node, &parse_distance, "a distance such as 250m");
            }

            std::optional<std::uint64_t> hash(const std::string_view path, const YAML::Node& node)
            {
                return literal<std::uint64_t>(path, node, &parse_hash, "a hash of 16 hexadecimal digits");
            }

            std::optional<cell_xyz> cell(const std::string_view path, const YAML::Node& node)
            {
                return literal<cell_xyz>(path, node, &parse_cell_id, "a cell id such as 16/34311/22477");
            }

            // An angle. A bare number is radians; warn_bare warns about it (task 15's open point), except for 0.
            std::optional<angle> angle_value(const std::string_view path, const YAML::Node& node, const bool warn_bare)
            {
                const std::optional<parsed_angle> parsed =
                    literal<parsed_angle>(path, node, &parse_angle, "an angle such as 90deg");
                if (!parsed)
                {
                    return std::nullopt;
                }
                if (parsed->bare && warn_bare && parsed->value.value != 0.0)
                {
                    warning(
                        path,
                        node,
                        std::format(
                            "'{}' has no unit and is taken as radians; write {}rad or a value in deg",
                            node.Scalar(),
                            node.Scalar()));
                }
                return parsed->value;
            }

            template<typename T>
            std::optional<T> enumeration(const std::string_view path, const YAML::Node& node)
            {
                const std::optional<std::string> text = scalar(path, node, "a name");
                if (!text)
                {
                    return std::nullopt;
                }
                const std::optional<T> value = from_string<T>(*text);
                if (!value)
                {
                    error(path, node, std::format("'{}' isn't one of {}", *text, names_of<T>()));
                }
                return value;
            }

            // A free-form parameter block as YAML text; null is none
            std::optional<std::string> yaml_block(const std::string_view path, const YAML::Node& node)
            {
                if (node.IsNull())
                {
                    return std::string{};
                }
                if (!node.IsMap())
                {
                    error(path, node, "must be a map of parameters");
                    return std::nullopt;
                }
                return detail::emit_block(node); // as canonical saving writes it (15.6)
            }

            // A list's elements, recorded; an error when it isn't a list
            bool sequence(const std::string_view path, const YAML::Node& node)
            {
                if (!node.IsSequence())
                {
                    error(path, node, "must be a list");
                    return false;
                }
                return true;
            }

            // A list of exactly count numbers through element (number or length)
            template<std::size_t Count, typename Element>
            std::optional<std::array<double, Count>>
                fixed_list(const std::string_view path, const YAML::Node& node, Element element)
            {
                if (!node.IsSequence() || node.size() != Count)
                {
                    error(path, node, std::format("must be a list of {} numbers", Count));
                    return std::nullopt;
                }
                std::array<double, Count> values{};
                bool ok = true;
                for (std::size_t i = 0; i < Count; ++i)
                {
                    const std::string item_path = index_path(path, i);
                    record(item_path, node[i]);
                    const std::optional<double> value = std::invoke(element, *this, item_path, node[i]);
                    ok = ok && value.has_value();
                    values[i] = value.value_or(0.0);
                }
                return ok ? std::optional{ values } : std::nullopt;
            }

            std::vector<std::string> strings(const std::string_view path, const YAML::Node& node)
            {
                std::vector<std::string> values;
                if (!sequence(path, node))
                {
                    return values;
                }
                for (std::size_t i = 0; i < node.size(); ++i)
                {
                    const std::string item_path = index_path(path, i);
                    record(item_path, node[i]);
                    if (std::optional<std::string> value = scalar(item_path, node[i], "a string"))
                    {
                        values.push_back(std::move(*value));
                    }
                }
                return values;
            }

        private:
            static std::optional<double> to_number(const std::string_view text) noexcept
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

            void
                add(const diagnostic_severity severity,
                    const std::string_view path,
                    const YAML::Node& node,
                    std::string message)
            {
                std::optional<source_location> location;
                if (node.Mark().line >= 0)
                {
                    location = at(node);
                }
                diagnostics_->push_back(
                    diagnostic{
                        .severity = severity,
                        .path = full_path(path),
                        .message = std::move(message),
                        .location = std::move(location),
                    });
            }

            std::string source_;
            std::string role_;
            std::vector<diagnostic>* diagnostics_;
            path_locations* locations_;
            std::vector<unknown_key>* unknown_keys_ = nullptr;
        };

        // A map with a fixed set of keys: unknown keys are warnings and are kept
        class map_view
        {
        public:
            map_view(
                reader& r,
                const YAML::Node& node,
                std::string path,
                const std::initializer_list<std::string_view> known) :
                reader_{ &r },
                node_{ node },
                path_{ std::move(path) }
            {
                if (!node.IsMap())
                {
                    r.error(path_, node, node.IsNull() ? "has no value; a map is expected" : "must be a map");
                    return;
                }
                valid_ = true;
                for (const auto& entry : node)
                {
                    const std::string key = entry.first.IsScalar() ? entry.first.Scalar() : std::string{};
                    if (std::ranges::find(known, std::string_view{ key }) == known.end())
                    {
                        r.unknown(join(path_, key), entry.first, entry.second);
                    }
                }
            }

            bool valid() const noexcept
            {
                return valid_;
            }

            const std::string& path() const noexcept
            {
                return path_;
            }

            const YAML::Node& node() const noexcept
            {
                return node_;
            }

            std::string child(const std::string_view key) const
            {
                return join(path_, key);
            }

            // The value of key, recorded, or an undefined node when it's missing
            YAML::Node get(const std::string_view key) const
            {
                if (!valid_)
                {
                    return YAML::Node{ YAML::NodeType::Undefined };
                }
                const YAML::Node& map = node_;
                YAML::Node value = map[std::string{ key }];
                if (value.IsDefined())
                {
                    reader_->record(child(key), value);
                }
                return value;
            }

            bool has(const std::string_view key) const
            {
                return valid_ && node_[std::string{ key }].IsDefined();
            }

            // The value of a required key; reports it at the map when it's missing
            YAML::Node require(const std::string_view key) const
            {
                YAML::Node value = get(key);
                if (valid_ && !value.IsDefined())
                {
                    reader_->error(child(key), node_, "is missing");
                }
                return value;
            }

        private:
            reader* reader_;
            YAML::Node node_;
            std::string path_;
            bool valid_ = false;
        };

        // Calls read(value) for the value of key when present, and assigns what it returns
        template<typename T, typename Read>
        void optional_field(const map_view& map, const std::string_view key, T& target, Read read)
        {
            const YAML::Node value = map.get(key);
            if (value.IsDefined())
            {
                if (auto parsed = read(map.child(key), value))
                {
                    target = std::move(*parsed);
                }
            }
        }

        template<typename T, typename Read>
        void required_field(const map_view& map, const std::string_view key, T& target, Read read)
        {
            const YAML::Node value = map.require(key);
            if (value.IsDefined())
            {
                if (auto parsed = read(map.child(key), value))
                {
                    target = std::move(*parsed);
                }
            }
        }

        // --- Comments ---

        // Whether the text has a comment: a '#' at the start of a line or after a space, outside quotes. Block scalars
        // aren't tracked, so a '#' after a space in a folded description counts too; that only shows a notice.
        bool has_comments(const std::string_view text) noexcept
        {
            // A quote opens a quoted scalar only where a token starts (quote"s is a plain scalar)
            const auto starts_token = [](const char c)
            { return c == '\n' || c == ' ' || c == '\t' || c == '[' || c == '{' || c == ','; };
            bool in_single = false;
            bool in_double = false;
            bool escaped = false; // after a backslash in a double-quoted scalar
            char previous = '\n';
            for (const char c : text)
            {
                if (escaped)
                {
                    escaped = false;
                }
                else if (c == '\n')
                {
                    in_single = false;
                    in_double = false;
                }
                else if (in_double)
                {
                    escaped = c == '\\';
                    in_double = c != '"';
                }
                else if (in_single)
                {
                    in_single = c != '\'';
                }
                else if (c == '\'' && (starts_token(previous) || previous == '\'')) // '' in a scalar reopens it
                {
                    in_single = true;
                }
                else if (c == '"' && starts_token(previous))
                {
                    in_double = true;
                }
                else if (
                    c == '#' && !in_single && !in_double && (previous == '\n' || previous == ' ' || previous == '\t'))
                {
                    return true;
                }
                previous = c;
            }
            return false;
        }

        // --- The file and its type key ---

        constexpr std::array<run_file_kind, 3> all_kinds{ run_file_kind::scenario,
                                                          run_file_kind::world_setup,
                                                          run_file_kind::host_setup };

        std::string_view kind_description(const run_file_kind kind) noexcept
        {
            switch (kind)
            {
            case run_file_kind::scenario:
                return "a scenario";
            case run_file_kind::world_setup:
                return "a world setup";
            case run_file_kind::host_setup:
                return "a host setup";
            }
            return "a run file";
        }

        // Checks the type key and its version; false stops parsing the file
        bool check_type_key(reader& r, const YAML::Node& root, const run_file_kind kind)
        {
            const std::string key{ type_key(kind) };
            const YAML::Node version_node = root[key];
            if (!version_node.IsDefined())
            {
                for (const run_file_kind other : all_kinds)
                {
                    if (other != kind && root[std::string{ type_key(other) }].IsDefined())
                    {
                        r.error(
                            type_key(other),
                            root,
                            std::format(
                                "this is {} ({}), not {}",
                                kind_description(other),
                                type_key(other),
                                kind_description(kind)));
                        return false;
                    }
                }
                r.error(
                    key,
                    root,
                    std::format(
                        "the type key {} is missing; {} starts with {}: {}",
                        key,
                        kind_description(kind),
                        key,
                        schema_version(kind)));
                return false;
            }

            r.record(key, version_node);
            const std::optional<int> version = r.integer<int>(key, version_node);
            if (!version)
            {
                return false;
            }
            if (kind == run_file_kind::scenario && *version == 1)
            {
                r.error(
                    key,
                    version_node,
                    "this is an iteration-1 scenario (avis_scenario: 1); iteration-1 scenarios aren't converted, "
                    "so write it again as avis_scenario: 2 with a world setup and host setups");
                return false;
            }
            if (*version != schema_version(kind))
            {
                r.error(
                    key,
                    version_node,
                    std::format(
                        "version {} isn't known; this build reads {}: {}", *version, key, schema_version(kind)));
                return false;
            }
            return true;
        }

        template<typename T, typename Fill>
        load_result<T> parse_file(
            const std::string_view text,
            const std::string_view source_name,
            const std::string_view role,
            const run_file_kind kind,
            Fill fill)
        {
            load_result<T> result;
            result.had_comments = has_comments(text);
            reader r{ source_name, role, result.diagnostics, result.locations };

            YAML::Node root;
            try
            {
                root = YAML::Load(std::string{ text });
            }
            catch (const YAML::ParserException& e)
            {
                result.diagnostics.push_back(
                    diagnostic{
                        .severity = diagnostic_severity::error,
                        .path = r.full_path(""),
                        .message = std::format("YAML syntax error: {}", e.msg),
                        .location = detail::to_source_location(source_name, e.mark),
                    });
                return result;
            }

            if (!root.IsDefined() || root.IsNull())
            {
                result.diagnostics.push_back(
                    diagnostic{
                        .severity = diagnostic_severity::error,
                        .path = r.full_path(""),
                        .message = std::format(
                            "the file is empty; {} starts with {}: {}",
                            kind_description(kind),
                            type_key(kind),
                            schema_version(kind)),
                        .location = source_location{ std::string{ source_name }, 1, 1 },
                    });
                return result;
            }
            if (!root.IsMap())
            {
                r.error("", root, "the file must be a map of keys");
                return result;
            }
            if (!check_type_key(r, root, kind))
            {
                return result;
            }

            T value;
            r.set_unknown_keys(&value.unknown_keys);
            try
            {
                fill(r, root, value);
            }
            catch (const YAML::Exception& e)
            {
                // A conversion the checks above didn't anticipate; reported, never thrown at the caller
                r.error("", root, std::format("couldn't read the file: {}", e.what()));
            }
            // In file order, as the fields were read section by section
            const auto position = [](const std::optional<source_location>& location)
            {
                return location ? std::pair{ location->line, location->column } :
                                  std::pair{ std::numeric_limits<int>::max(), 0 };
            };
            std::ranges::stable_sort(result.diagnostics, {}, [&](const diagnostic& d) { return position(d.location); });
            std::ranges::stable_sort(
                value.unknown_keys,
                {},
                [&](const unknown_key& key) { return position(locate(result.locations, r.full_path(key.path))); });

            if (!has_errors(result.diagnostics))
            {
                result.value = std::move(value);
            }
            return result;
        }

        // --- Shared parts ---

        std::optional<setup_pose> read_pose(reader& r, const std::string& path, const YAML::Node& node)
        {
            const map_view map{ r, node, path, { "position", "yaw" } };
            if (!map.valid())
            {
                return std::nullopt;
            }
            setup_pose pose;
            bool ok = true;
            const YAML::Node position = map.require("position");
            if (position.IsDefined())
            {
                const std::string position_path = map.child("position");
                if (!position.IsSequence() || (position.size() != 2 && position.size() != 3))
                {
                    r.error(position_path, position, "must be a list of 2 or 3 numbers: [x, y] or [x, y, z]");
                    ok = false;
                }
                else
                {
                    std::array<double, 3> xyz{};
                    for (std::size_t i = 0; i < position.size(); ++i)
                    {
                        const std::string item = index_path(position_path, i);
                        r.record(item, position[i]);
                        const std::optional<double> value = r.length(item, position[i]);
                        ok = ok && value.has_value();
                        xyz[i] = value.value_or(0.0);
                    }
                    pose.x = xyz[0];
                    pose.y = xyz[1];
                    if (position.size() == 3)
                    {
                        pose.z = xyz[2];
                    }
                }
            }
            else
            {
                ok = false;
            }
            optional_field(
                map,
                "yaw",
                pose.yaw,
                [&](const std::string& p, const YAML::Node& n) { return r.angle_value(p, n, true); });
            return ok ? std::optional{ pose } : std::nullopt;
        }

        std::optional<file_reference> read_mesh_reference(reader& r, const std::string& path, const YAML::Node& node)
        {
            const map_view map{ r, node, path, { "file", "hash" } };
            if (!map.valid())
            {
                return std::nullopt;
            }
            file_reference reference;
            required_field(
                map, "file", reference.path, [&](const std::string& p, const YAML::Node& n) { return r.string(p, n); });
            optional_field(
                map, "hash", reference.hash, [&](const std::string& p, const YAML::Node& n) { return r.hash(p, n); });
            return reference;
        }

        // --- Scenario ---

        void read_visualization(reader& r, const map_view& map, visualization_settings& v)
        {
            if (const YAML::Node node = map.get("lidar"); node.IsDefined())
            {
                const map_view lidar{ r, node, map.child("lidar"), { "color_mode", "point_size" } };
                optional_field(
                    lidar,
                    "color_mode",
                    v.lidar.color_mode,
                    [&](const std::string& p, const YAML::Node& n) { return r.enumeration<lidar_color_mode>(p, n); });
                optional_field(
                    lidar,
                    "point_size",
                    v.lidar.point_size,
                    [&](const std::string& p, const YAML::Node& n) { return r.number(p, n); });
            }

            if (const YAML::Node node = map.get("environment"); node.IsDefined())
            {
                const map_view environment{ r, node, map.child("environment"), { "sun", "sky" } };
                if (const YAML::Node sun = environment.get("sun"); sun.IsDefined())
                {
                    const std::string sun_path = environment.child("sun");
                    if (sun.IsScalar())
                    {
                        if (sun.Scalar() == "world")
                        {
                            v.environment.sun = world_sun{};
                        }
                        else
                        {
                            r.error(
                                sun_path,
                                sun,
                                std::format(
                                    "'{}' isn't a sun: world, or {{ azimuth, elevation, illuminance }}", sun.Scalar()));
                        }
                    }
                    else
                    {
                        const map_view override_map{ r, sun, sun_path, { "azimuth", "elevation", "illuminance" } };
                        if (override_map.valid())
                        {
                            sun_override o;
                            required_field(
                                override_map,
                                "azimuth",
                                o.azimuth,
                                [&](const std::string& p, const YAML::Node& n) { return r.angle_value(p, n, true); });
                            required_field(
                                override_map,
                                "elevation",
                                o.elevation,
                                [&](const std::string& p, const YAML::Node& n) { return r.angle_value(p, n, true); });
                            required_field(
                                override_map,
                                "illuminance",
                                o.illuminance,
                                [&](const std::string& p, const YAML::Node& n) { return r.number(p, n); });
                            v.environment.sun = o;
                        }
                    }
                }
                optional_field(
                    environment,
                    "sky",
                    v.environment.sky,
                    [&](const std::string& p, const YAML::Node& n) { return r.string(p, n); });
            }

            if (const YAML::Node node = map.get("camera"); node.IsDefined())
            {
                const map_view camera{ r, node, map.child("camera"), { "mode", "follow" } };
                optional_field(
                    camera,
                    "mode",
                    v.camera.mode,
                    [&](const std::string& p, const YAML::Node& n) { return r.enumeration<camera_mode>(p, n); });
                if (const YAML::Node follow_node = camera.get("follow"); follow_node.IsDefined())
                {
                    const map_view follow{ r, follow_node, camera.child("follow"), { "target", "offset", "lag" } };
                    optional_field(
                        follow,
                        "target",
                        v.camera.follow.target,
                        [&](const std::string& p, const YAML::Node& n) { return r.string(p, n); });
                    optional_field(
                        follow,
                        "offset",
                        v.camera.follow.offset,
                        [&](const std::string& p, const YAML::Node& n)
                        { return r.fixed_list<3>(p, n, &reader::length); });
                    optional_field(
                        follow,
                        "lag",
                        v.camera.follow.lag,
                        [&](const std::string& p, const YAML::Node& n) { return r.duration(p, n); });
                }
            }

            if (const YAML::Node node = map.get("layers"); node.IsDefined())
            {
                const std::string layers_path = map.child("layers");
                if (!node.IsMap())
                {
                    r.error(layers_path, node, "must be a map from host ids to lists of layers");
                }
                else
                {
                    for (const auto& entry : node)
                    {
                        const std::string host = entry.first.Scalar();
                        const std::string host_path = join(layers_path, host);
                        r.record(host_path, entry.second);
                        v.layers[host] = r.strings(host_path, entry.second);
                    }
                }
            }

            if (const YAML::Node node = map.get("plots"); node.IsDefined())
            {
                const std::string plots_path = map.child("plots");
                if (r.sequence(plots_path, node))
                {
                    for (std::size_t i = 0; i < node.size(); ++i)
                    {
                        const std::string plot_path = index_path(plots_path, i);
                        r.record(plot_path, node[i]);
                        const map_view plot{ r, node[i], plot_path, { "signals" } };
                        plot_settings settings;
                        required_field(
                            plot,
                            "signals",
                            settings.signals,
                            [&](const std::string& p, const YAML::Node& n)
                            { return std::optional{ r.strings(p, n) }; });
                        v.plots.push_back(std::move(settings));
                    }
                }
            }

            if (const YAML::Node node = map.get("pause_on"); node.IsDefined())
            {
                v.pause_on = node.IsNull() ? std::vector<std::string>{} : r.strings(map.child("pause_on"), node);
            }
        }

        void fill_scenario(reader& r, const YAML::Node& root, scenario& s)
        {
            const map_view map{
                r, root, "", { "avis_scenario", "name", "description", "simulation", "world", "hosts", "visualization" }
            };
            optional_field(
                map, "name", s.name, [&](const std::string& p, const YAML::Node& n) { return r.string(p, n); });
            optional_field(
                map,
                "description",
                s.description,
                [&](const std::string& p, const YAML::Node& n) { return r.string(p, n); });

            if (const YAML::Node node = map.require("simulation"); node.IsDefined())
            {
                const map_view simulation{
                    r, node, "simulation", { "timestep", "random_seed", "duration", "time_scale" }
                };
                optional_field(
                    simulation,
                    "timestep",
                    s.simulation.timestep,
                    [&](const std::string& p, const YAML::Node& n) { return r.duration(p, n); });
                optional_field(
                    simulation,
                    "random_seed",
                    s.simulation.random_seed,
                    [&](const std::string& p, const YAML::Node& n) { return r.integer<std::uint64_t>(p, n); });
                if (const YAML::Node duration = simulation.get("duration"); duration.IsDefined())
                {
                    if (duration.IsScalar() && duration.Scalar() == "recorded")
                    {
                        s.simulation.duration = recorded_duration{};
                    }
                    else if (const auto value = r.duration(simulation.child("duration"), duration))
                    {
                        s.simulation.duration = *value;
                    }
                }
                optional_field(
                    simulation,
                    "time_scale",
                    s.simulation.time_scale,
                    [&](const std::string& p, const YAML::Node& n) { return r.number(p, n); });
            }

            if (const YAML::Node node = map.require("world"); node.IsDefined())
            {
                const map_view world{ r, node, "world", { "setup", "hash" } };
                required_field(
                    world,
                    "setup",
                    s.world.path,
                    [&](const std::string& p, const YAML::Node& n) { return r.string(p, n); });
                optional_field(
                    world,
                    "hash",
                    s.world.hash,
                    [&](const std::string& p, const YAML::Node& n) { return r.hash(p, n); });
            }

            if (const YAML::Node node = map.require("hosts"); node.IsDefined() && r.sequence("hosts", node))
            {
                for (std::size_t i = 0; i < node.size(); ++i)
                {
                    const std::string host_path = index_path("hosts", i);
                    r.record(host_path, node[i]);
                    const map_view host{
                        r, node[i], host_path, { "id", "setup", "hash", "spawn", "route", "visibility_group" }
                    };
                    host_entry entry;
                    const auto string = [&](const std::string& p, const YAML::Node& n) { return r.string(p, n); };
                    required_field(host, "id", entry.id, string);
                    required_field(host, "setup", entry.setup.path, string);
                    optional_field(
                        host,
                        "hash",
                        entry.setup.hash,
                        [&](const std::string& p, const YAML::Node& n) { return r.hash(p, n); });
                    required_field(host, "spawn", entry.spawn, string);
                    optional_field(
                        host,
                        "route",
                        entry.route,
                        [&](const std::string& p, const YAML::Node& n)
                        { return std::optional<std::optional<std::string>>{ r.string(p, n) }; });
                    optional_field(host, "visibility_group", entry.visibility_group, string);
                    s.hosts.push_back(std::move(entry));
                }
            }

            if (const YAML::Node node = map.get("visualization"); node.IsDefined())
            {
                const map_view visualization{
                    r, node, "visualization", { "lidar", "environment", "camera", "layers", "plots", "pause_on" }
                };
                if (visualization.valid())
                {
                    read_visualization(r, visualization, s.visualization);
                }
            }
        }

        // --- World setup ---

        void fill_world_setup(reader& r, const YAML::Node& root, world_setup& w)
        {
            const map_view map{ r,
                                root,
                                "",
                                { "avis_world_setup",
                                  "name",
                                  "world",
                                  "window",
                                  "actors",
                                  "routes",
                                  "spawns",
                                  "run_anchor",
                                  "active_radius" } };
            const auto string = [&](const std::string& p, const YAML::Node& n) { return r.string(p, n); };
            optional_field(map, "name", w.name, string);

            if (const YAML::Node node = map.require("world"); node.IsDefined())
            {
                const map_view world{ r, node, "world", { "id", "manifest_hash" } };
                required_field(world, "id", w.world.id, string);
                optional_field(
                    world,
                    "manifest_hash",
                    w.world.manifest_hash,
                    [&](const std::string& p, const YAML::Node& n) { return r.hash(p, n); });
            }

            if (const YAML::Node node = map.require("window"); node.IsDefined())
            {
                const map_view window{ r, node, "window", { "frames", "start", "end" } };
                if (window.valid())
                {
                    if (window.has("frames"))
                    {
                        if (window.has("start") || window.has("end"))
                        {
                            r.error("window", node, "has both frames and times; give one of them");
                        }
                        const map_view frames{ r, window.get("frames"), window.child("frames"), { "start", "end" } };
                        frame_window value;
                        const auto index = [&](const std::string& p, const YAML::Node& n)
                        { return r.integer<std::uint64_t>(p, n); };
                        required_field(frames, "start", value.start, index);
                        required_field(frames, "end", value.end, index);
                        w.window = value;
                    }
                    else
                    {
                        time_window value;
                        const auto time = [&](const std::string& p, const YAML::Node& n) { return r.duration(p, n); };
                        required_field(window, "start", value.start, time);
                        required_field(window, "end", value.end, time);
                        w.window = value;
                    }
                }
            }

            if (const YAML::Node node = map.get("actors"); node.IsDefined())
            {
                const map_view actors{ r, node, "actors", { "recorded", "stationary", "added" } };
                optional_field(
                    actors,
                    "recorded",
                    w.actors.recorded,
                    [&](const std::string& p, const YAML::Node& n) { return r.boolean(p, n); });
                optional_field(
                    actors,
                    "stationary",
                    w.actors.stationary,
                    [&](const std::string& p, const YAML::Node& n) { return r.enumeration<stationary_actors>(p, n); });
                if (const YAML::Node added = actors.get("added"); added.IsDefined())
                {
                    const std::string added_path = actors.child("added");
                    if (r.sequence(added_path, added))
                    {
                        for (std::size_t i = 0; i < added.size(); ++i)
                        {
                            const std::string actor_path = index_path(added_path, i);
                            r.record(actor_path, added[i]);
                            const map_view actor{ r, added[i], actor_path, { "class", "pose", "extent" } };
                            added_actor value;
                            required_field(actor, "class", value.class_name, string);
                            required_field(
                                actor,
                                "pose",
                                value.pose,
                                [&](const std::string& p, const YAML::Node& n) { return read_pose(r, p, n); });
                            required_field(
                                actor,
                                "extent",
                                value.extent,
                                [&](const std::string& p, const YAML::Node& n)
                                { return r.fixed_list<3>(p, n, &reader::number); });
                            w.actors.added.push_back(std::move(value));
                        }
                    }
                }
            }

            if (const YAML::Node node = map.get("routes"); node.IsDefined() && r.sequence("routes", node))
            {
                for (std::size_t i = 0; i < node.size(); ++i)
                {
                    const std::string route_path = index_path("routes", i);
                    r.record(route_path, node[i]);
                    const map_view route{ r, node[i], route_path, { "name", "points", "speed_hints" } };
                    std::string name;
                    required_field(route, "name", name, string);
                    if (!route.has("points"))
                    {
                        if (route.has("speed_hints"))
                        {
                            r.error(
                                route.child("speed_hints"),
                                route.get("speed_hints"),
                                "only a drawn route (with points) has speed hints");
                        }
                        w.routes.emplace_back(pack_route{ std::move(name) });
                        continue;
                    }

                    drawn_route drawn{ .name = std::move(name) };
                    const std::string points_path = route.child("points");
                    const YAML::Node points = route.get("points");
                    if (r.sequence(points_path, points))
                    {
                        for (std::size_t p = 0; p < points.size(); ++p)
                        {
                            const std::string point_path = index_path(points_path, p);
                            r.record(point_path, points[p]);
                            if (const auto point = r.fixed_list<2>(point_path, points[p], &reader::length))
                            {
                                drawn.points.push_back(*point);
                            }
                        }
                    }
                    if (const YAML::Node hints = route.get("speed_hints"); hints.IsDefined())
                    {
                        const std::string hints_path = route.child("speed_hints");
                        if (r.sequence(hints_path, hints))
                        {
                            for (std::size_t h = 0; h < hints.size(); ++h)
                            {
                                const std::string hint_path = index_path(hints_path, h);
                                r.record(hint_path, hints[h]);
                                if (const auto hint = r.number(hint_path, hints[h]))
                                {
                                    drawn.speed_hints.push_back(*hint);
                                }
                            }
                        }
                    }
                    w.routes.emplace_back(std::move(drawn));
                }
            }

            if (const YAML::Node node = map.get("spawns"); node.IsDefined() && r.sequence("spawns", node))
            {
                for (std::size_t i = 0; i < node.size(); ++i)
                {
                    const std::string spawn_path = index_path("spawns", i);
                    r.record(spawn_path, node[i]);
                    const map_view spawn{ r, node[i], spawn_path, { "name", "on_route", "at", "pose" } };
                    if (!spawn.valid())
                    {
                        continue;
                    }
                    spawn_point value;
                    required_field(spawn, "name", value.name, string);
                    const bool on_route = spawn.has("on_route");
                    const bool at_pose = spawn.has("pose");
                    if (on_route == at_pose)
                    {
                        r.error(
                            spawn_path,
                            node[i],
                            on_route ? "has both on_route and pose; give one of them" :
                                       "needs on_route (with at) or pose");
                    }
                    else if (on_route)
                    {
                        route_spawn placement;
                        required_field(spawn, "on_route", placement.route, string);
                        optional_field(
                            spawn,
                            "at",
                            placement.at,
                            [&](const std::string& p, const YAML::Node& n) { return r.distance(p, n); });
                        value.placement = std::move(placement);
                    }
                    else
                    {
                        if (spawn.has("at"))
                        {
                            r.error(spawn.child("at"), spawn.get("at"), "only a spawn on a route has at");
                        }
                        pose_spawn placement;
                        required_field(
                            spawn,
                            "pose",
                            placement.pose,
                            [&](const std::string& p, const YAML::Node& n) { return read_pose(r, p, n); });
                        value.placement = std::move(placement);
                    }
                    w.spawns.push_back(std::move(value));
                }
            }

            if (const YAML::Node node = map.get("run_anchor"); node.IsDefined())
            {
                if (node.IsScalar() && node.Scalar() == "auto")
                {
                    w.run_anchor = automatic{};
                }
                else if (const auto cell = r.cell("run_anchor", node))
                {
                    w.run_anchor = *cell;
                }
            }

            if (const YAML::Node node = map.get("active_radius"); node.IsDefined())
            {
                if (node.IsScalar() && node.Scalar() == "auto")
                {
                    w.active_radius = automatic{};
                }
                else if (const auto radius = r.distance("active_radius", node))
                {
                    w.active_radius = *radius;
                }
            }
        }

        // --- Host setup ---

        void read_kind_parameters(reader& r, const std::string& path, const YAML::Node& node, sensor_entry& sensor)
        {
            const auto string = [&](const std::string& p, const YAML::Node& n) { return r.string(p, n); };
            const auto flag = [&](const std::string& p, const YAML::Node& n) { return r.boolean(p, n); };
            switch (sensor.kind)
            {
            case sensor_kind::camera:
                {
                    const map_view map{
                        r,
                        node,
                        path,
                        { "width", "height", "format", "encoding", "calibration", "max_distance", "see_own_vehicle" }
                    };
                    if (!map.valid())
                    {
                        return;
                    }
                    camera_kind_settings camera;
                    const auto size = [&](const std::string& p, const YAML::Node& n)
                    { return std::optional<std::optional<std::uint32_t>>{ r.integer<std::uint32_t>(p, n) }; };
                    optional_field(map, "width", camera.width, size);
                    optional_field(map, "height", camera.height, size);
                    const auto name = [&](const std::string& p, const YAML::Node& n)
                    { return std::optional<std::optional<std::string>>{ r.string(p, n) }; };
                    optional_field(map, "format", camera.format, name);
                    optional_field(map, "encoding", camera.encoding, name);
                    optional_field(
                        map,
                        "calibration",
                        camera.calibration,
                        [&](const std::string& p, const YAML::Node& n)
                        { return std::optional<std::optional<std::string>>{ r.yaml_block(p, n) }; });
                    optional_field(
                        map,
                        "max_distance",
                        camera.max_distance,
                        [&](const std::string& p, const YAML::Node& n)
                        { return std::optional<std::optional<double>>{ r.distance(p, n) }; });
                    optional_field(
                        map,
                        "see_own_vehicle",
                        camera.see_own_vehicle,
                        [&](const std::string& p, const YAML::Node& n)
                        { return std::optional<std::optional<bool>>{ flag(p, n) }; });
                    sensor.camera = std::move(camera);
                    return;
                }
            case sensor_kind::lidar:
                {
                    const map_view map{ r, node, path, { "encoding", "channels", "see_own_vehicle" } };
                    if (!map.valid())
                    {
                        return;
                    }
                    lidar_kind_settings lidar;
                    optional_field(
                        map,
                        "encoding",
                        lidar.encoding,
                        [&](const std::string& p, const YAML::Node& n)
                        { return std::optional<std::optional<std::string>>{ string(p, n) }; });
                    optional_field(
                        map,
                        "channels",
                        lidar.channels,
                        [&](const std::string& p, const YAML::Node& n)
                        { return std::optional<std::optional<std::vector<std::string>>>{ r.strings(p, n) }; });
                    optional_field(
                        map,
                        "see_own_vehicle",
                        lidar.see_own_vehicle,
                        [&](const std::string& p, const YAML::Node& n)
                        { return std::optional<std::optional<bool>>{ flag(p, n) }; });
                    sensor.lidar = std::move(lidar);
                    return;
                }
            case sensor_kind::gnss_imu:
                r.error(path, node, "a gnss_imu sensor has no kind parameters");
                return;
            }
        }

        // [x, y, z, roll, pitch, yaw]: lengths, then angles. 04 §2.4 says bare numbers are radians, so they aren't
        // warned about here.
        std::optional<mount_pose> read_mount(reader& r, const std::string& path, const YAML::Node& node)
        {
            if (!node.IsSequence() || node.size() != 6)
            {
                r.error(path, node, "must be a list of 6 values: [x, y, z, roll, pitch, yaw]");
                return std::nullopt;
            }
            mount_pose mount;
            bool ok = true;
            for (std::size_t i = 0; i < 6; ++i)
            {
                const std::string item = index_path(path, i);
                r.record(item, node[i]);
                if (i < 3)
                {
                    const std::optional<double> value = r.length(item, node[i]);
                    ok = ok && value.has_value();
                    mount.position[i] = value.value_or(0.0);
                }
                else
                {
                    const std::optional<angle> value = r.angle_value(item, node[i], false);
                    ok = ok && value.has_value();
                    mount.rotation[i - 3] = value.value_or(angle{});
                }
            }
            return ok ? std::optional{ mount } : std::nullopt;
        }

        void fill_host_setup(reader& r, const YAML::Node& root, host_setup& h)
        {
            const map_view map{
                r,
                root,
                "",
                { "avis_host_setup", "name", "vehicle", "sensors", "model", "privileged", "actuation_delay" }
            };
            const auto string = [&](const std::string& p, const YAML::Node& n) { return r.string(p, n); };
            optional_field(map, "name", h.name, string);

            if (const YAML::Node node = map.require("vehicle"); node.IsDefined())
            {
                const map_view vehicle{ r, node, "vehicle", { "contact_mesh", "display_model" } };
                required_field(
                    vehicle,
                    "contact_mesh",
                    h.vehicle.contact_mesh,
                    [&](const std::string& p, const YAML::Node& n) { return read_mesh_reference(r, p, n); });
                optional_field(
                    vehicle,
                    "display_model",
                    h.vehicle.display_model,
                    [&](const std::string& p, const YAML::Node& n)
                    { return std::optional<std::optional<file_reference>>{ read_mesh_reference(r, p, n) }; });
            }

            if (const YAML::Node node = map.get("sensors"); node.IsDefined() && r.sequence("sensors", node))
            {
                for (std::size_t i = 0; i < node.size(); ++i)
                {
                    const std::string sensor_path = index_path("sensors", i);
                    r.record(sensor_path, node[i]);
                    const map_view sensor{ r,
                                           node[i],
                                           sensor_path,
                                           { "name",
                                             "kind",
                                             "model",
                                             "pose_binding",
                                             "mount",
                                             "rate_hz",
                                             "phase_ns",
                                             "kind_parameters",
                                             "parameters" } };
                    sensor_entry value;
                    required_field(sensor, "name", value.name, string);
                    bool kind_known = false;
                    required_field(
                        sensor,
                        "kind",
                        value.kind,
                        [&](const std::string& p, const YAML::Node& n)
                        {
                            auto kind = r.enumeration<sensor_kind>(p, n);
                            kind_known = kind.has_value();
                            return kind;
                        });
                    required_field(sensor, "model", value.model, string);
                    optional_field(
                        sensor,
                        "pose_binding",
                        value.binding,
                        [&](const std::string& p, const YAML::Node& n) { return r.enumeration<pose_binding>(p, n); });
                    optional_field(
                        sensor,
                        "mount",
                        value.mount,
                        [&](const std::string& p, const YAML::Node& n) { return read_mount(r, p, n); });
                    optional_field(
                        sensor,
                        "rate_hz",
                        value.rate_hz,
                        [&](const std::string& p, const YAML::Node& n)
                        { return std::optional<std::optional<double>>{ r.number(p, n) }; });
                    optional_field(
                        sensor,
                        "phase_ns",
                        value.phase,
                        [&](const std::string& p, const YAML::Node& n)
                        {
                            const auto ns = r.integer<std::int64_t>(p, n);
                            return ns ? std::optional{ simulation_duration{ *ns } } : std::nullopt;
                        });
                    if (const YAML::Node kind_parameters = sensor.get("kind_parameters");
                        kind_parameters.IsDefined() && kind_known)
                    {
                        read_kind_parameters(r, sensor.child("kind_parameters"), kind_parameters, value);
                    }
                    optional_field(
                        sensor,
                        "parameters",
                        value.parameters,
                        [&](const std::string& p, const YAML::Node& n) { return r.yaml_block(p, n); });
                    h.sensors.push_back(std::move(value));
                }
            }

            if (const YAML::Node node = map.require("model"); node.IsDefined())
            {
                const map_view model{ r, node, "model", { "name", "parameters" } };
                required_field(model, "name", h.model.name, string);
                optional_field(
                    model,
                    "parameters",
                    h.model.parameters,
                    [&](const std::string& p, const YAML::Node& n) { return r.yaml_block(p, n); });
            }

            if (const YAML::Node node = map.get("privileged"); node.IsDefined())
            {
                const map_view privileged{ r, node, "privileged", { "ideal_objects", "world_geometry" } };
                const auto flag = [&](const std::string& p, const YAML::Node& n) { return r.boolean(p, n); };
                optional_field(privileged, "ideal_objects", h.privileged.ideal_objects, flag);
                optional_field(privileged, "world_geometry", h.privileged.world_geometry, flag);
            }

            optional_field(
                map,
                "actuation_delay",
                h.actuation_delay,
                [&](const std::string& p, const YAML::Node& n) { return r.integer<std::uint32_t>(p, n); });
        }
    } // namespace

    std::optional<source_location> locate(const path_locations& locations, std::string_view path)
    {
        for (;;)
        {
            if (const auto found = locations.find(path); found != locations.end())
            {
                return found->second;
            }
            const std::size_t cut = path.find_last_of(".[");
            if (cut == std::string_view::npos || cut == 0)
            {
                return std::nullopt;
            }
            path = path.substr(0, cut);
        }
    }

    std::optional<run_file_header> detect_run_file_kind(const std::string_view text)
    {
        std::size_t start = 0;
        while (start < text.size())
        {
            std::size_t end = text.find('\n', start);
            if (end == std::string_view::npos)
            {
                end = text.size();
            }
            std::string_view line = text.substr(start, end - start);
            start = end + 1;

            const std::size_t first = line.find_first_not_of(" \t\r");
            if (first == std::string_view::npos)
            {
                continue;
            }
            line = line.substr(first);
            if (line.starts_with('#') || line.starts_with("---") || line.starts_with("%"))
            {
                continue;
            }
            if (const std::size_t comment = line.find(" #"); comment != std::string_view::npos)
            {
                line = line.substr(0, comment);
            }
            line = line.substr(0, line.find_last_not_of(" \t\r") + 1);

            for (const run_file_kind kind : all_kinds)
            {
                const std::string_view key = type_key(kind);
                if (line.starts_with(key) && line.size() > key.size() && line[key.size()] == ':')
                {
                    std::string_view value = line.substr(key.size() + 1);
                    value = value.substr(std::min(value.size(), value.find_first_not_of(" \t")));
                    int version = 0;
                    const auto [last, code] = std::from_chars(value.data(), value.data() + value.size(), version);
                    if (value.empty() || code != std::errc{} || last != value.data() + value.size())
                    {
                        return std::nullopt;
                    }
                    return run_file_header{ kind, version };
                }
            }
            return std::nullopt;
        }
        return std::nullopt;
    }

    load_result<scenario> parse_scenario(const std::string_view text, const std::string_view source_name)
    {
        return parse_file<scenario>(text, source_name, "", run_file_kind::scenario, &fill_scenario);
    }

    load_result<world_setup>
        parse_world_setup(const std::string_view text, const std::string_view source_name, const std::string_view role)
    {
        return parse_file<world_setup>(text, source_name, role, run_file_kind::world_setup, &fill_world_setup);
    }

    load_result<host_setup>
        parse_host_setup(const std::string_view text, const std::string_view source_name, const std::string_view role)
    {
        return parse_file<host_setup>(text, source_name, role, run_file_kind::host_setup, &fill_host_setup);
    }
} // namespace avis::simulation
