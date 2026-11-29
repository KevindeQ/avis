#include "world/record_hashes.h"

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

namespace avis::world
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

        std::uint64_t sequence_of(const std::span<const std::byte> frame)
        {
            const auto header = network::decode_header(frame);
            return header ? header->sequence : 0;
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

    std::uint64_t result_hash(protocol::world::step_result result)
    {
        result.timings.clear();
        const auto frame = network::encode_message(result.step_index, result);
        return frame ? simulation::content_hash(frame->span()) : 0;
    }

    result<std::unique_ptr<record_hashes>> record_hashes::create(const std::filesystem::path& path)
    {
        auto file = std::make_unique<std::ofstream>(path, std::ios::binary | std::ios::trunc);
        if (!*file)
        {
            const std::u8string text = path.generic_u8string();
            return std::unexpected{ make_error(
                generic_error_kind::invalid_configuration,
                std::format("--record-hashes: couldn't create {}", reinterpret_cast<const char*>(text.c_str()))) };
        }
        return std::make_unique<record_hashes>(std::move(file));
    }

    record_hashes::record_hashes(std::unique_ptr<std::ostream> output) : output_{ std::move(output) }
    {
        *output_ << "# avis world record-hashes 1: run step kind name sequence xxh3\n";
        output_->flush();
    }

    void record_hashes::begin_run()
    {
        const std::scoped_lock lock{ mutex_ };
        ++run_;
        requests_.clear();
    }

    void record_hashes::request_answered(
        const wh::request_prefix& prefix, const std::string_view request, const std::span<const std::byte> reply)
    {
        const std::uint64_t hash = simulation::content_hash(reply);
        const std::scoped_lock lock{ mutex_ };
        requests_.emplace(prefix.step_index, prefix.host_id, prefix.request_index, std::string{ request }, hash);
    }

    void record_hashes::step(
        const std::span<const item> samples,
        const std::span<const item> stream,
        const protocol::world::step_result& result)
    {
        const std::uint64_t step = result.step_index;
        const std::scoped_lock lock{ mutex_ };
        for (const item& sample : samples)
        {
            write(
                "sample",
                { .step = step,
                  .name = sample.name,
                  .sequence = sequence_of(sample.frame),
                  .hash = sample_hash(sample.frame) });
        }
        for (const item& message : stream)
        {
            write(
                "stream",
                { .step = step,
                  .name = message.name,
                  .sequence = sequence_of(message.frame),
                  .hash = simulation::content_hash(message.frame) });
        }
        // A request of a later step is written with it
        while (!requests_.empty() && std::get<0>(*requests_.begin()) <= step)
        {
            const auto entry = requests_.extract(requests_.begin());
            const auto& [of_step, host, index, request, hash] = entry.value();
            write(
                "request",
                { .step = of_step, .name = std::format("{}/{}", host, request), .sequence = index, .hash = hash });
        }
        write("reply", { .step = step, .name = "step_result", .sequence = step, .hash = result_hash(result) });
        output_->flush();
        if (!*output_ && !failed_)
        {
            failed_ = true;
            log::get("world")->error("step {}: the hashes couldn't be written; the file is incomplete", step);
        }
    }

    void record_hashes::write(const std::string_view kind, const line& entry)
    {
        *output_ << std::format(
            "{}\t{}\t{}\t{}\t{}\t{:016x}\n", run_, entry.step, kind, escaped(entry.name), entry.sequence, entry.hash);
    }
} // namespace avis::world
