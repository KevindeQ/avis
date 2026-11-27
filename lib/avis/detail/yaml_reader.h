#ifndef AVIS_LIB_DETAIL_YAML_READER_H
#define AVIS_LIB_DETAIL_YAML_READER_H

// Private to AVIS_LIB: the checked reads of a data file in YAML (a world asset pack's manifest.yaml and routes.yaml, a
// sequence pack's manifest.yaml and rig.yaml). Each check is one call that throws a yaml_failure naming the file, line,
// column and key path; the parser's entry point turns it into the result. Kind is the error kind of the parser's
// layer, found with make_error by argument-dependent lookup (world_asset_error_kind, dataset_error_kind).

#include "avis/error.h"
#include "avis/geo/cell_id.h"

#include <yaml-cpp/yaml.h>

#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <limits>
#include <string>
#include <string_view>
#include <system_error>

namespace avis::detail
{
    struct yaml_failure
    {
        avis::error error;
    };

    template<typename Kind>
    class yaml_reader
    {
    public:
        yaml_reader(const std::string_view source, const Kind kind) : source_{ source }, kind_{ kind } {}

        [[noreturn]] void
            fail(const YAML::Node& node, const std::string_view path, const std::string_view message) const
        {
            fail_at(node.Mark(), path, message, kind_);
        }

        [[noreturn]] void fail(
            const YAML::Node& node, const std::string_view path, const std::string_view message, const Kind kind) const
        {
            fail_at(node.Mark(), path, message, kind);
        }

        [[noreturn]] void
            fail_at(const YAML::Mark& mark, const std::string_view path, const std::string_view message) const
        {
            fail_at(mark, path, message, kind_);
        }

        [[noreturn]] void fail_at(
            const YAML::Mark& mark, const std::string_view path, const std::string_view message, const Kind kind) const
        {
            // yaml-cpp counts from 0 and uses -1 when it has no position
            const int line = mark.line >= 0 ? mark.line + 1 : 0;
            const int column = mark.column >= 0 ? mark.column + 1 : 0;
            throw yaml_failure{ make_error(
                kind,
                path.empty() ? std::format("{}:{}:{}: {}", source_, line, column, message) :
                               std::format("{}:{}:{}: {}: {}", source_, line, column, path, message)) };
        }

        // The whole document, a mapping
        YAML::Node load(const std::string& text) const
        {
            YAML::Node root;
            try
            {
                root = YAML::Load(text);
            }
            catch (const YAML::ParserException& exception)
            {
                fail_at(exception.mark, "", std::format("isn't valid YAML: {}", exception.msg));
            }
            if (!root.IsMap())
            {
                fail(root, "", "isn't a mapping");
            }
            return root;
        }

        static bool present(const YAML::Node& node) noexcept
        {
            return node.IsDefined() && !node.IsNull();
        }

        YAML::Node member(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
        {
            YAML::Node node = parent[std::string{ key }];
            if (!present(node))
            {
                fail(parent, path, "is missing");
            }
            return node;
        }

        YAML::Node map(const YAML::Node& node, const std::string_view path) const
        {
            if (!node.IsMap())
            {
                fail(node, path, "isn't a mapping");
            }
            return node;
        }

        YAML::Node map(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
        {
            return map(member(parent, key, path), path);
        }

        YAML::Node sequence(const YAML::Node& node, const std::string_view path) const
        {
            if (!node.IsSequence())
            {
                fail(node, path, "isn't a list");
            }
            return node;
        }

        YAML::Node sequence(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
        {
            return sequence(member(parent, key, path), path);
        }

        std::string text(const YAML::Node& node, const std::string_view path) const
        {
            if (!node.IsScalar())
            {
                fail(node, path, "isn't a string");
            }
            return node.Scalar();
        }

        std::string text(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
        {
            return text(member(parent, key, path), path);
        }

        std::int64_t integer(
            const YAML::Node& node,
            const std::string_view path,
            const std::int64_t minimum = std::numeric_limits<std::int64_t>::min(),
            const std::int64_t maximum = std::numeric_limits<std::int64_t>::max()) const
        {
            std::int64_t value = 0;
            if (!node.IsScalar() || !YAML::convert<std::int64_t>::decode(node, value))
            {
                fail(node, path, "isn't an integer");
            }
            if (value < minimum || value > maximum)
            {
                fail(node, path, std::format("{} isn't in {} … {}", value, minimum, maximum));
            }
            return value;
        }

        std::int64_t integer(
            const YAML::Node& parent,
            const std::string_view key,
            const std::string_view path,
            const std::int64_t minimum = std::numeric_limits<std::int64_t>::min(),
            const std::int64_t maximum = std::numeric_limits<std::int64_t>::max()) const
        {
            return integer(member(parent, key, path), path, minimum, maximum);
        }

        // A finite number. Decimal text is read with std::from_chars, so it's the nearest double (Python's repr writes
        // the shortest text that reads back exactly); other YAML forms go through yaml-cpp.
        double number(
            const YAML::Node& node,
            const std::string_view path,
            const double minimum = -std::numeric_limits<double>::infinity(),
            const double maximum = std::numeric_limits<double>::infinity()) const
        {
            double value = 0.0;
            if (!node.IsScalar())
            {
                fail(node, path, "isn't a finite number");
            }
            const std::string& scalar = node.Scalar();
            const char* const end = scalar.data() + scalar.size();
            const auto [last, error] = std::from_chars(scalar.data(), end, value);
            if (error != std::errc{} || last != end)
            {
                if (!YAML::convert<double>::decode(node, value))
                {
                    fail(node, path, "isn't a finite number");
                }
            }
            if (!std::isfinite(value))
            {
                fail(node, path, "isn't a finite number");
            }
            if (value < minimum || value > maximum)
            {
                fail(node, path, std::format("{} isn't in {} … {}", value, minimum, maximum));
            }
            return value;
        }

        double number(
            const YAML::Node& parent,
            const std::string_view key,
            const std::string_view path,
            const double minimum = -std::numeric_limits<double>::infinity(),
            const double maximum = std::numeric_limits<double>::infinity()) const
        {
            return number(member(parent, key, path), path, minimum, maximum);
        }

        bool boolean(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
        {
            const YAML::Node node = member(parent, key, path);
            bool value = false;
            if (!node.IsScalar() || !YAML::convert<bool>::decode(node, value))
            {
                fail(node, path, "isn't true or false");
            }
            return value;
        }

        // 16 lowercase hexadecimal digits
        std::uint64_t hash(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
        {
            const YAML::Node node = member(parent, key, path);
            const std::string value = text(node, path);
            std::uint64_t hash = 0;
            if (value.size() != 16)
            {
                fail(node, path, "isn't 16 lowercase hexadecimal digits");
            }
            for (const char c : value)
            {
                std::uint64_t digit = 0;
                if (c >= '0' && c <= '9')
                {
                    digit = static_cast<std::uint64_t>(c - '0');
                }
                else if (c >= 'a' && c <= 'f')
                {
                    digit = static_cast<std::uint64_t>(c - 'a' + 10);
                }
                else
                {
                    fail(node, path, "isn't 16 lowercase hexadecimal digits");
                }
                hash = (hash << 4) | digit;
            }
            return hash;
        }

        // A "z/x/y" cell id at the given level
        geo::cell_id cell(const YAML::Node& node, const std::string_view path, const std::uint8_t level) const
        {
            const result<geo::cell_id> cell = geo::cell_id::from_string(text(node, path));
            if (!cell)
            {
                fail(node, path, std::format("isn't a cell id (z/x/y): {}", cell.error().message));
            }
            if (cell->level() != level)
            {
                fail(node, path, std::format("'{}' is at level {}, not {}", cell->to_string(), cell->level(), level));
            }
            return *cell;
        }

        std::string_view source() const noexcept
        {
            return source_;
        }

    private:
        std::string_view source_;
        Kind kind_;
    };
} // namespace avis::detail

#endif
