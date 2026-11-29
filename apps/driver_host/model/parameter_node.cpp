#include "driver_host/model/parameter_node.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <optional>
#include <system_error>
#include <utility>
#include <variant>

namespace avis::driver_host::model
{
    // A copy of the YAML, so that reading it on any thread is safe (a YAML::Node's isn't)
    struct parameter_node::value
    {
        struct entry
        {
            std::string key;
            std::shared_ptr<const value> node;
        };

        using map_type = std::vector<entry>;
        using list_type = std::vector<std::string>; // of scalars, the only lists a schema has

        std::variant<std::string, list_type, map_type> content;

        const value* child(const std::string_view key) const noexcept
        {
            if (const map_type* map = std::get_if<map_type>(&content))
            {
                const auto found = std::ranges::find(*map, key, &entry::key);
                if (found != map->end())
                {
                    return found->node.get();
                }
            }
            return nullptr;
        }

        // Of a key that's unknown to the schema and passed on, anything may come, nested lists too: those and other
        // nodes a model can't read are left out
        static std::shared_ptr<const value> from(const YAML::Node& node)
        {
            auto out = std::make_shared<value>();
            if (node.IsScalar())
            {
                out->content = node.Scalar();
            }
            else if (node.IsSequence())
            {
                list_type list;
                for (const auto& item : node)
                {
                    if (!item.IsScalar())
                    {
                        return nullptr;
                    }
                    list.push_back(item.Scalar());
                }
                out->content = std::move(list);
            }
            else if (node.IsMap())
            {
                map_type map;
                for (const auto& item : node)
                {
                    if (!item.first.IsScalar())
                    {
                        continue;
                    }
                    if (auto child = from(item.second))
                    {
                        map.push_back({ .key = item.first.Scalar(), .node = std::move(child) });
                    }
                }
                out->content = std::move(map);
            }
            else
            {
                return nullptr;
            }
            return out;
        }
    };

    namespace
    {
        // The whole text as a number, as the schema reads it
        std::optional<double> to_number(const std::string& text) noexcept
        {
            double number = 0.0;
            const char* const last = text.data() + text.size();
            const auto [end, code] = std::from_chars(text.data(), last, number, std::chars_format::general);
            return code == std::errc{} && end == last && std::isfinite(number) ? std::optional{ number } : std::nullopt;
        }

        std::optional<std::int64_t> to_integer(const std::string& text) noexcept
        {
            std::int64_t integer = 0;
            const char* const last = text.data() + text.size();
            const auto [end, code] = std::from_chars(text.data(), last, integer);
            return code == std::errc{} && end == last ? std::optional{ integer } : std::nullopt;
        }

        std::optional<bool> to_boolean(const std::string& text)
        {
            bool boolean = false;
            return YAML::convert<bool>::decode(YAML::Node{ text }, boolean) ? std::optional{ boolean } : std::nullopt;
        }

        std::optional<std::string> to_text(const std::string& text)
        {
            return text;
        }

        [[noreturn]] void fail(const std::string_view path, const std::string_view what)
        {
            throw parameter_error{ std::format("parameter {}: {}", path, what) };
        }

        template<typename T>
        T scalar(
            const std::string* const text,
            const std::string_view path,
            std::optional<T> (*convert)(const std::string&),
            const std::string_view expected)
        {
            if (text != nullptr)
            {
                if (auto converted = convert(*text))
                {
                    return *std::move(converted);
                }
            }
            fail(path, std::format("isn't {}", expected));
        }

        template<typename T>
        std::vector<T> list(
            const std::vector<std::string>* const texts,
            const std::string_view path,
            std::optional<T> (*convert)(const std::string&),
            const std::string_view expected)
        {
            if (texts == nullptr)
            {
                fail(path, "isn't a list");
            }
            std::vector<T> out;
            out.reserve(texts->size());
            for (std::size_t i = 0; i < texts->size(); ++i)
            {
                out.push_back(scalar<T>(&(*texts)[i], std::format("{}[{}]", path, i), convert, expected));
            }
            return out;
        }
    } // namespace

    parameter_node::parameter_node() : node_{ std::make_shared<value>(value{ .content = value::map_type{} }) } {}

    parameter_node::parameter_node(std::shared_ptr<const value> node, std::string path) noexcept :
        node_{ std::move(node) },
        path_{ std::move(path) }
    {}

    result<parameter_node> parameter_node::parse(const std::string_view yaml_text)
    {
        const auto failure = [](std::string message)
        { return std::unexpected{ error{ .domain = error_domain::parse, .message = std::move(message) } }; };
        try
        {
            const YAML::Node root = YAML::Load(std::string{ yaml_text });
            if (!root.IsDefined() || root.IsNull())
            {
                return parameter_node{};
            }
            if (!root.IsMap())
            {
                return failure("parameters: expected a mapping");
            }
            return parameter_node{ value::from(root), {} };
        }
        catch (const YAML::Exception& exception)
        {
            return failure(
                std::format(
                    "parameters: {}:{}: {}", exception.mark.line + 1, exception.mark.column + 1, exception.msg));
        }
    }

    const parameter_node::value* parameter_node::find(std::string_view path) const noexcept
    {
        const value* node = node_.get();
        while (node != nullptr)
        {
            const std::size_t dot = path.find('.');
            node = node->child(path.substr(0, dot));
            if (dot == std::string_view::npos)
            {
                break;
            }
            path.remove_prefix(dot + 1);
        }
        return node;
    }

    std::string parameter_node::full_path(const std::string_view path) const
    {
        return path_.empty() ? std::string{ path } : std::format("{}.{}", path_, path);
    }

    const parameter_node::value& parameter_node::at(const std::string_view path) const
    {
        if (const value* const node = find(path))
        {
            return *node;
        }
        fail(full_path(path), "doesn't exist");
    }

    bool parameter_node::contains(const std::string_view path) const noexcept
    {
        return find(path) != nullptr;
    }

    std::vector<std::string> parameter_node::keys() const
    {
        std::vector<std::string> out;
        for (const value::entry& entry : std::get<value::map_type>(node_->content))
        {
            out.push_back(entry.key);
        }
        return out;
    }

    parameter_node parameter_node::map(const std::string_view path) const
    {
        const value& node = at(path);
        if (!std::holds_alternative<value::map_type>(node.content))
        {
            fail(full_path(path), "isn't a map");
        }
        // Shares the root's ownership
        return parameter_node{ std::shared_ptr<const value>{ node_, &node }, full_path(path) };
    }

    double parameter_node::number(const std::string_view path) const
    {
        return scalar<double>(std::get_if<std::string>(&at(path).content), full_path(path), to_number, "a number");
    }

    std::int64_t parameter_node::integer(const std::string_view path) const
    {
        return scalar<std::int64_t>(
            std::get_if<std::string>(&at(path).content), full_path(path), to_integer, "a whole number");
    }

    bool parameter_node::boolean(const std::string_view path) const
    {
        return scalar<bool>(std::get_if<std::string>(&at(path).content), full_path(path), to_boolean, "true or false");
    }

    std::string parameter_node::text(const std::string_view path) const
    {
        return scalar<std::string>(std::get_if<std::string>(&at(path).content), full_path(path), to_text, "text");
    }

    Eigen::Vector3d parameter_node::vector3(const std::string_view path) const
    {
        const std::vector<double> components = numbers(path);
        if (components.size() != 3)
        {
            fail(full_path(path), "isn't a list of 3 numbers");
        }
        return { components[0], components[1], components[2] };
    }

    std::vector<double> parameter_node::numbers(const std::string_view path) const
    {
        return list<double>(std::get_if<value::list_type>(&at(path).content), full_path(path), to_number, "a number");
    }

    std::vector<std::int64_t> parameter_node::integers(const std::string_view path) const
    {
        return list<std::int64_t>(
            std::get_if<value::list_type>(&at(path).content), full_path(path), to_integer, "a whole number");
    }

    std::vector<bool> parameter_node::booleans(const std::string_view path) const
    {
        return list<bool>(
            std::get_if<value::list_type>(&at(path).content), full_path(path), to_boolean, "true or false");
    }

    std::vector<std::string> parameter_node::texts(const std::string_view path) const
    {
        return list<std::string>(std::get_if<value::list_type>(&at(path).content), full_path(path), to_text, "text");
    }
} // namespace avis::driver_host::model
