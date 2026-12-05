#include "ui/parameter_yaml.h"

#include <yaml-cpp/yaml.h>

#include <format>
#include <ranges>
#include <vector>

namespace avis::workbench::ui
{
    namespace
    {
        std::vector<std::string> split_path(const std::string_view path)
        {
            std::vector<std::string> parts;
            for (const auto part : std::views::split(path, '.'))
            {
                parts.emplace_back(part.begin(), part.end());
            }
            return parts;
        }

        error parse_failure(std::string message)
        {
            return avis::error{ .domain = error_domain::parse, .code = 0, .message = std::move(message) };
        }

        YAML::Node load(const std::string_view text)
        {
            if (text.find_first_not_of(" \t\r\n") == std::string_view::npos)
            {
                return YAML::Node{ YAML::NodeType::Map };
            }
            return YAML::Load(std::string{ text });
        }

        // Removes the key, then the maps it leaves empty on the way up
        void erase_at(YAML::Node map, const std::vector<std::string>& parts, const std::size_t index)
        {
            if (!map.IsMap() || !map[parts[index]])
            {
                return;
            }
            if (index + 1 == parts.size())
            {
                map.remove(parts[index]);
                return;
            }
            YAML::Node child = map[parts[index]];
            erase_at(child, parts, index + 1);
            if (child.IsMap() && child.size() == 0)
            {
                map.remove(parts[index]);
            }
        }

        // Scalars and sequences of scalars in flow style, maps in block style
        void set_styles(YAML::Node node)
        {
            if (node.IsSequence())
            {
                node.SetStyle(YAML::EmitterStyle::Flow);
                return;
            }
            if (node.IsMap())
            {
                node.SetStyle(YAML::EmitterStyle::Block);
                for (auto entry : node)
                {
                    set_styles(entry.second);
                }
            }
        }
    } // namespace

    std::string parameter_value_at(const std::string_view block, const std::string_view path)
    {
        try
        {
            YAML::Node node = load(block);
            for (const std::string& part : split_path(path))
            {
                if (!node.IsMap())
                {
                    return {};
                }
                node.reset(node[part]);
                if (!node)
                {
                    return {};
                }
            }
            if (node.IsScalar())
            {
                return node.Scalar();
            }
            YAML::Emitter out;
            out.SetSeqFormat(YAML::Flow);
            out.SetMapFormat(YAML::Flow);
            out << node;
            return out.c_str();
        }
        catch (const YAML::Exception&)
        {
            return {};
        }
    }

    result<std::string> set_parameter_value(
        const std::string_view block, const std::string_view path, const std::string_view value_yaml)
    {
        const std::vector<std::string> parts = split_path(path);
        if (parts.empty() || std::ranges::any_of(parts, &std::string::empty))
        {
            return std::unexpected{ parse_failure(std::format("'{}' isn't a parameter path", path)) };
        }
        try
        {
            YAML::Node root = load(block);
            if (!root.IsMap())
            {
                return std::unexpected{ parse_failure("the parameters aren't a map") };
            }
            if (value_yaml.empty())
            {
                erase_at(root, parts, 0);
            }
            else
            {
                const YAML::Node value = YAML::Load(std::string{ value_yaml });
                YAML::Node map = root;
                for (std::size_t i = 0; i + 1 < parts.size(); ++i)
                {
                    YAML::Node child = map[parts[i]];
                    if (!child.IsDefined() || child.IsNull())
                    {
                        child = YAML::Node{ YAML::NodeType::Map };
                        map[parts[i]] = child;
                    }
                    else if (!child.IsMap())
                    {
                        return std::unexpected{ parse_failure(std::format("'{}' isn't a map", parts[i])) };
                    }
                    map.reset(child);
                }
                map[parts.back()] = value;
            }
            if (root.size() == 0)
            {
                return std::string{};
            }
            set_styles(root);
            YAML::Emitter out;
            out << root;
            return std::string{ out.c_str() } + "\n";
        }
        catch (const YAML::Exception& failure)
        {
            return std::unexpected{ parse_failure(failure.what()) };
        }
    }
} // namespace avis::workbench::ui
