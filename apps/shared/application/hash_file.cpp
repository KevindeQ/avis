#include "application/hash_file.h"

#include "application/executable.h"

#include "avis/log.h"
#include "avis/network/framing.h"
#include "avis/network/protocol/world_host/sensor_payloads.h"
#include "avis/network/qoi.h"
#include "avis/simulation/run_file_hash.h"

#include <array>
#include <format>
#include <fstream>
#include <optional>
#include <utility>
#include <vector>

namespace avis::application
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        // Rows without padding; nullopt for a stride or size that doesn't fit, or an encoding that isn't decoded here
        std::optional<std::vector<std::uint8_t>> decoded_pixels(const wh::camera_image& image)
        {
            if (image.encoding == wh::image_encoding::qoi)
            {
                auto decoded = network::qoi_decode(image.data);
                if (!decoded)
                {
                    return std::nullopt;
                }
                return std::move(decoded->pixels);
            }
            if (image.encoding != wh::image_encoding::raw)
            {
                return std::nullopt;
            }
            const std::size_t row = std::size_t{ image.width } * wh::bytes_per_pixel(image.format);
            if (image.row_stride < row || image.data.size() < std::size_t{ image.row_stride } * image.height)
            {
                return std::nullopt;
            }
            std::vector<std::uint8_t> pixels;
            pixels.reserve(row * image.height);
            for (std::size_t y = 0; y < image.height; ++y)
            {
                const auto first = image.data.begin() + static_cast<std::ptrdiff_t>(y * image.row_stride);
                pixels.insert(pixels.end(), first, first + static_cast<std::ptrdiff_t>(row));
            }
            return pixels;
        }

        std::string escaped(const std::string_view name)
        {
            std::string text;
            text.reserve(name.size());
            for (const char c : name)
            {
                switch (c)
                {
                case '\\':
                    text += "\\\\";
                    break;
                case '\t':
                    text += "\\t";
                    break;
                case '\n':
                    text += "\\n";
                    break;
                case '\r':
                    text += "\\r";
                    break;
                default:
                    text += c;
                    break;
                }
            }
            return text;
        }
    } // namespace

    std::uint64_t sample_hash(const std::span<const std::byte> frame)
    {
        const auto header = network::decode_header(frame);
        if (!header || header->message_type != protocol::message_type::camera_image)
        {
            return simulation::content_hash(frame);
        }
        auto decoded = network::decode_message<wh::camera_image>(frame);
        if (!decoded)
        {
            return simulation::content_hash(frame);
        }
        wh::camera_image& image = decoded->second;
        const auto pixels = decoded_pixels(image);
        if (!pixels)
        {
            return simulation::content_hash(frame);
        }
        // Everything but how the pixels were sent
        image.encoding = wh::image_encoding::raw;
        image.row_stride = 0;
        image.data.clear();
        const auto rest = network::encode_message(header->sequence, image);
        const std::array<std::uint64_t, 2> hashes{ rest ? simulation::content_hash(rest->span()) : 0,
                                                   simulation::content_hash(std::as_bytes(std::span{ *pixels })) };
        return simulation::content_hash(std::as_bytes(std::span{ hashes }));
    }

    std::uint64_t sequence_of(const std::span<const std::byte> frame)
    {
        const auto header = network::decode_header(frame);
        return header ? header->sequence : 0;
    }

    result<std::unique_ptr<std::ostream>> hash_file::create(const std::filesystem::path& path)
    {
        auto file = std::make_unique<std::ofstream>(path, std::ios::binary | std::ios::trunc);
        if (!*file)
        {
            return std::unexpected{ make_error(
                generic_error_kind::invalid_configuration,
                std::format("--record-hashes: couldn't create {}", utf8(path))) };
        }
        return file;
    }

    hash_file::hash_file(std::unique_ptr<std::ostream> output, const std::string_view process, std::string logger) :
        output_{ std::move(output) },
        logger_{ std::move(logger) }
    {
        *output_ << std::format("# avis {} record-hashes 1: run step kind name sequence xxh3\n", process);
        output_->flush();
    }

    void hash_file::write(
        const std::uint64_t step,
        const std::string_view kind,
        const std::string_view name,
        const std::uint64_t sequence,
        const std::uint64_t hash)
    {
        *output_ << std::format("{}\t{}\t{}\t{}\t{}\t{:016x}\n", run_, step, kind, escaped(name), sequence, hash);
    }

    void hash_file::flush(const std::uint64_t step)
    {
        output_->flush();
        if (!*output_ && !failed_)
        {
            failed_ = true;
            log::get(logger_)->error("step {}: the hashes couldn't be written; the file is incomplete", step);
        }
    }
} // namespace avis::application
