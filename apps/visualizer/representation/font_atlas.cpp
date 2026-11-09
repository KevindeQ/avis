#include "representation/font_atlas.h"

#include "rendering/yaml_reading.h"

#include "avis/io/error.h"
#include "avis/scene/assets/image.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace avis::visualizer::representation
{
    namespace
    {
        namespace yaml_reading = rendering::yaml_reading;

        constexpr std::uint64_t format_version = 1;

        std::uint64_t pair_key(const char32_t left, const char32_t right) noexcept
        {
            return (std::uint64_t{ left } << 32) | std::uint64_t{ right };
        }

        // Reads the keys of one document: the first failure sticks, and later reads do nothing
        class document_reader
        {
        public:
            explicit document_reader(const yaml_reading::reader& reader) : reader_{ reader } {}

            YAML::Node required(const YAML::Node& map, const std::string_view key, const std::string_view map_path)
            {
                if (failure_)
                {
                    return {};
                }
                result<YAML::Node> found = reader_.required(map, key, map_path);
                if (!found)
                {
                    failure_ = std::move(found).error();
                    return {};
                }
                return *found;
            }

            float number(const YAML::Node& node, const std::string_view path)
            {
                if (failure_)
                {
                    return 0.0f;
                }
                result<double> value = reader_.number(node, path);
                if (!value)
                {
                    failure_ = std::move(value).error();
                    return 0.0f;
                }
                return static_cast<float>(*value);
            }

            std::uint64_t unsigned_integer(const YAML::Node& node, const std::string_view path)
            {
                if (failure_)
                {
                    return 0;
                }
                result<std::uint64_t> value = reader_.unsigned_integer(node, path);
                if (!value)
                {
                    failure_ = std::move(value).error();
                    return 0;
                }
                return *value;
            }

            // A sequence of exactly N numbers
            template<std::size_t N>
            std::array<float, N> numbers(const YAML::Node& node, const std::string_view path)
            {
                std::array<float, N> values{};
                if (failure_)
                {
                    return values;
                }
                if (!node.IsSequence() || node.size() != N)
                {
                    fail(node, path, std::format("expected a sequence of {} numbers", N));
                    return values;
                }
                for (std::size_t index = 0; index < N; ++index)
                {
                    values[index] = number(node[index], yaml_reading::element_path(path, index));
                }
                return values;
            }

            void expect_sequence(const YAML::Node& node, const std::string_view path)
            {
                if (failure_)
                {
                    return;
                }
                if (result<void> checked = reader_.expect_sequence(node, path); !checked)
                {
                    failure_ = std::move(checked).error();
                }
            }

            void fail(const YAML::Node& node, const std::string_view path, const std::string_view message)
            {
                if (!failure_)
                {
                    failure_ = reader_.error_at(node, path, message);
                }
            }

            bool failed() const noexcept
            {
                return failure_.has_value();
            }

            error take_failure()
            {
                return std::move(*failure_);
            }

        private:
            const yaml_reading::reader& reader_;
            std::optional<error> failure_;
        };

        Eigen::Vector4f to_rectangle(const std::array<float, 4>& values)
        {
            return { values[0], values[1], values[2], values[3] };
        }

        bool valid_rectangle(const Eigen::Vector4f& uv) noexcept
        {
            return uv.minCoeff() >= 0.0f && uv.maxCoeff() <= 1.0f && uv[0] <= uv[2] && uv[1] <= uv[3];
        }

        result<std::vector<std::byte>> read_bytes(const std::filesystem::path& path)
        {
            std::ifstream file{ path, std::ios::binary };
            if (!file)
            {
                return std::unexpected(
                    io::make_error(
                        io::error_kind::not_found,
                        std::format("the label font file {} can't be opened", path.string())));
            }
            std::vector<char> characters{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
            std::vector<std::byte> bytes(characters.size());
            std::ranges::transform(characters, bytes.begin(), [](const char value) { return std::byte(value); });
            return bytes;
        }
    } // namespace

    const glyph_metrics* font_metrics::find(const char32_t codepoint) const noexcept
    {
        const auto found = glyphs.find(codepoint);
        return found != glyphs.end() ? &found->second : nullptr;
    }

    float font_metrics::kerning(const char32_t left, const char32_t right) const noexcept
    {
        const auto found = kerning_pairs.find(pair_key(left, right));
        return found != kerning_pairs.end() ? found->second : 0.0f;
    }

    result<font_metrics> parse_font_metrics(const std::string_view json, const std::string_view source_name)
    {
        const yaml_reading::reader reader{ source_name };
        YAML::Node root;
        try
        {
            root = YAML::Load(std::string{ json });
        }
        catch (const YAML::Exception& exception)
        {
            return std::unexpected(reader.error_at(exception.mark, "", exception.msg));
        }
        if (result<void> checked = reader.expect_map(root, ""); !checked)
        {
            return std::unexpected(std::move(checked).error());
        }

        document_reader read{ reader };
        const YAML::Node version = read.required(root, "avis_font_atlas", "");
        const std::uint64_t version_number = read.unsigned_integer(version, "avis_font_atlas");
        if (!read.failed() && version_number != format_version)
        {
            read.fail(version, "avis_font_atlas", std::format("expected format {}", format_version));
        }

        font_metrics metrics;
        metrics.pixel_height = read.number(read.required(root, "pixel_height", ""), "pixel_height");
        metrics.ascender = read.number(read.required(root, "ascender", ""), "ascender");
        metrics.descender = read.number(read.required(root, "descender", ""), "descender");
        metrics.line_height = read.number(read.required(root, "line_height", ""), "line_height");
        metrics.width = static_cast<std::uint32_t>(read.unsigned_integer(read.required(root, "width", ""), "width"));
        metrics.height = static_cast<std::uint32_t>(read.unsigned_integer(read.required(root, "height", ""), "height"));
        const YAML::Node solid = read.required(root, "solid", "");
        metrics.solid = to_rectangle(read.numbers<4>(solid, "solid"));
        if (!read.failed() && (metrics.pixel_height <= 0.0f || metrics.width == 0 || metrics.height == 0))
        {
            read.fail(root, "", "expected a positive pixel_height, width and height");
        }
        if (!read.failed() && !valid_rectangle(metrics.solid))
        {
            read.fail(solid, "solid", "expected a uv rectangle in [0, 1]");
        }

        const YAML::Node glyphs = read.required(root, "glyphs", "");
        read.expect_sequence(glyphs, "glyphs");
        for (std::size_t index = 0; !read.failed() && index < glyphs.size(); ++index)
        {
            const YAML::Node entry = glyphs[index];
            const std::string path = yaml_reading::element_path("glyphs", index);
            const YAML::Node codepoint_node = read.required(entry, "codepoint", path);
            const std::uint64_t codepoint =
                read.unsigned_integer(codepoint_node, yaml_reading::child_path(path, "codepoint"));
            glyph_metrics glyph;
            glyph.advance =
                read.number(read.required(entry, "advance", path), yaml_reading::child_path(path, "advance"));
            const auto bearing =
                read.numbers<2>(read.required(entry, "bearing", path), yaml_reading::child_path(path, "bearing"));
            const auto size =
                read.numbers<2>(read.required(entry, "size", path), yaml_reading::child_path(path, "size"));
            const YAML::Node uv = read.required(entry, "uv", path);
            glyph.uv = to_rectangle(read.numbers<4>(uv, yaml_reading::child_path(path, "uv")));
            if (read.failed())
            {
                break;
            }
            glyph.bearing = { bearing[0], bearing[1] };
            glyph.size = { size[0], size[1] };
            if (codepoint > 0x10FFFF)
            {
                read.fail(codepoint_node, yaml_reading::child_path(path, "codepoint"), "expected a Unicode codepoint");
            }
            else if (glyph.size.minCoeff() < 0.0f)
            {
                read.fail(entry, yaml_reading::child_path(path, "size"), "expected a size of 0 or more");
            }
            else if (!valid_rectangle(glyph.uv))
            {
                read.fail(uv, yaml_reading::child_path(path, "uv"), "expected a uv rectangle in [0, 1]");
            }
            else if (!metrics.glyphs.emplace(static_cast<char32_t>(codepoint), glyph).second)
            {
                read.fail(
                    codepoint_node,
                    yaml_reading::child_path(path, "codepoint"),
                    std::format("U+{:04X} is listed twice", codepoint));
            }
        }

        const YAML::Node kerning = read.required(root, "kerning", "");
        read.expect_sequence(kerning, "kerning");
        for (std::size_t index = 0; !read.failed() && index < kerning.size(); ++index)
        {
            const std::string path = yaml_reading::element_path("kerning", index);
            const auto pair = read.numbers<3>(kerning[index], path);
            if (read.failed())
            {
                break;
            }
            const auto left = static_cast<char32_t>(pair[0]);
            const auto right = static_cast<char32_t>(pair[1]);
            if (metrics.find(left) == nullptr || metrics.find(right) == nullptr)
            {
                read.fail(kerning[index], path, "expected a pair of the atlas's glyphs");
                break;
            }
            metrics.kerning_pairs[pair_key(left, right)] = pair[2];
        }

        if (read.failed())
        {
            return std::unexpected(read.take_failure());
        }
        return metrics;
    }

    std::filesystem::path font_metrics_path(const std::filesystem::path& base)
    {
        std::filesystem::path path = base;
        path += ".json";
        return path;
    }

    std::filesystem::path font_texture_path(const std::filesystem::path& base, const float scale)
    {
        std::filesystem::path path = base;
        path += scale > 1.0f ? "@2x.png" : ".png";
        return path;
    }

    result<font_atlas> load_font_atlas(const std::filesystem::path& base, const float device_pixel_ratio)
    {
        const std::filesystem::path metrics_path = font_metrics_path(base);
        result<std::vector<std::byte>> json = read_bytes(metrics_path);
        if (!json)
        {
            return std::unexpected(std::move(json).error());
        }
        result<font_metrics> metrics = parse_font_metrics(
            std::string_view{ reinterpret_cast<const char*>(json->data()), json->size() }, metrics_path.string());
        if (!metrics)
        {
            return std::unexpected(std::move(metrics).error());
        }

        const float scale = device_pixel_ratio > high_dpi_threshold ? 2.0f : 1.0f;
        const std::filesystem::path texture_path = font_texture_path(base, scale);
        result<std::vector<std::byte>> png = read_bytes(texture_path);
        if (!png)
        {
            return std::unexpected(std::move(png).error());
        }
        result<scene::texture_data> texture =
            scene::decode_image(*png, true, std::format("the label font atlas {}", texture_path.string()));
        if (!texture)
        {
            return std::unexpected(std::move(texture).error());
        }
        const auto expected_width = static_cast<std::uint32_t>(static_cast<float>(metrics->width) * scale);
        const auto expected_height = static_cast<std::uint32_t>(static_cast<float>(metrics->height) * scale);
        if (texture->width != expected_width || texture->height != expected_height)
        {
            return std::unexpected(make_error(
                generic_error_kind::invalid_configuration,
                std::format(
                    "the label font atlas {} is {}x{}, its metrics expect {}x{}; bake it again with dt font-atlas",
                    texture_path.string(),
                    texture->width,
                    texture->height,
                    expected_width,
                    expected_height)));
        }
        texture->generate_mips = false; // drawn near 1:1; mips would bleed between glyphs
        return font_atlas{ .metrics = std::move(*metrics), .texture = std::move(*texture), .scale = scale };
    }
} // namespace avis::visualizer::representation
