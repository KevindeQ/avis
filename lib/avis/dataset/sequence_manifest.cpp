#include "avis/dataset/sequence_manifest.h"

#include "yaml_text.h"

#include "avis/detail/yaml_reader.h"
#include "avis/io/mapped_file.h"

#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <string>
#include <utility>
#include <xxhash.h>

namespace avis::dataset
{
    namespace
    {
        constexpr std::array<std::string_view, 5> product_names{
            "poses", "fused_points", "labels", "boxes", "label_taxonomy"
        };
        constexpr std::array<std::string_view, 3> lidar_channel_names{ "intensity", "ring", "time_offset" };

        constexpr std::int64_t count_maximum = std::numeric_limits<std::int64_t>::max();

        class manifest_parser : public avis::detail::yaml_reader<dataset_error_kind>
        {
        public:
            explicit manifest_parser(const std::string_view source) :
                yaml_reader{ source, dataset_error_kind::pack_invalid }
            {}

            sequence_manifest parse(const std::string& text) const
            {
                const YAML::Node root = load(text);
                const std::int64_t version = integer(root, "avis_pack", "avis_pack");
                if (version != sequence_manifest_version)
                {
                    fail(
                        root["avis_pack"],
                        "avis_pack",
                        std::format("is {}; this build reads {}", version, sequence_manifest_version));
                }

                sequence_manifest manifest;
                manifest.dataset = this->text(root, "dataset", "dataset");
                manifest.sequence = this->text(root, "sequence", "sequence");
                manifest.source_version = this->text(root, "source_version", "source_version");
                manifest.packer_version = this->text(root, "packer_version", "packer_version");
                const YAML::Node adapter = map(root, "adapter", "adapter");
                manifest.adapter_name = this->text(adapter, "name", "adapter.name");
                manifest.adapter_version = this->text(adapter, "version", "adapter.version");
                manifest.time_base_ns = integer(root, "time_base_ns", "time_base_ns");
                manifest.epoch = number(root, "epoch", "epoch");

                parse_geo_frame(map(root, "geo_frame", "geo_frame"), manifest);

                if (const YAML::Node frames = root["frames"]; present(frames))
                {
                    map(frames, "frames");
                    sequence_manifest::frame_range range{
                        .first = integer(frames, "first", "frames.first", 0),
                        .last = integer(frames, "last", "frames.last", 0),
                    };
                    if (range.last < range.first)
                    {
                        fail(
                            frames,
                            "frames",
                            std::format("ends at {} before it starts at {}", range.last, range.first));
                    }
                    if (const YAML::Node source = frames["source"]; present(source))
                    {
                        range.source = this->text(source, "frames.source");
                    }
                    manifest.frames = std::move(range);
                }

                const YAML::Node split = member(root, "split", "split");
                const std::string split_text = this->text(split, "split");
                if (split_text == "train")
                {
                    manifest.split = dataset::split::train;
                }
                else if (split_text == "test")
                {
                    manifest.split = dataset::split::test;
                }
                else if (split_text == "none")
                {
                    manifest.split = dataset::split::none;
                }
                else
                {
                    fail(split, "split", std::format("'{}' isn't train, test or none", split_text));
                }

                parse_products(member(root, "products", "products"), manifest);

                if (const YAML::Node rig = root["rig"]; present(rig))
                {
                    map(rig, "rig");
                    manifest.rig = file_entry{ .file = this->text(rig, "file", "rig.file"),
                                               .xxh3 = hash(rig, "xxh3", "rig.xxh3") };
                    if (const YAML::Node sensors = rig["sensors"]; present(sensors))
                    {
                        manifest.rig_sensors = static_cast<std::uint32_t>(
                            integer(sensors, "rig.sensors", 0, std::numeric_limits<std::uint32_t>::max()));
                    }
                }

                if (const YAML::Node streams = root["streams"]; present(streams))
                {
                    for (const auto& item : map(streams, "streams"))
                    {
                        const std::string name = this->text(item.first, "streams");
                        const std::string path = std::format("streams.{}", name);
                        if (manifest.streams.contains(name))
                        {
                            fail(item.first, "streams", std::format("lists '{}' twice", name));
                        }
                        manifest.streams.emplace(name, parse_stream(item.second, path));
                    }
                }

                if (const YAML::Node boxes = root["boxes"]; present(boxes))
                {
                    map(boxes, "boxes");
                    manifest.boxes = sequence_manifest::boxes_entry{
                        .file = { .file = this->text(boxes, "file", "boxes.file"),
                                  .xxh3 = hash(boxes, "xxh3", "boxes.xxh3") },
                        .objects = count(boxes, "objects", "boxes.objects"),
                        .frames = count(boxes, "frames", "boxes.frames"),
                    };
                }

                if (const YAML::Node pointcloud = root["pointcloud"]; present(pointcloud))
                {
                    map(pointcloud, "pointcloud");
                    manifest.pointcloud = sequence_manifest::pointcloud_entry{
                        .file = { .file = this->text(pointcloud, "file", "pointcloud.file"),
                                  .xxh3 = hash(pointcloud, "xxh3", "pointcloud.xxh3") },
                        .tiles = count(pointcloud, "tiles", "pointcloud.tiles"),
                        .points = count(pointcloud, "points", "pointcloud.points"),
                    };
                }

                manifest.content_hash = hash(root, "content_hash", "content_hash");

                // Each file once: the content hash and verify_hashes go by file
                const std::vector<file_entry> files = manifest.files();
                for (std::size_t index = 1; index < files.size(); ++index)
                {
                    if (files[index].file == files[index - 1].file)
                    {
                        fail(root, "", std::format("names the file '{}' twice", files[index].file));
                    }
                }
                return manifest;
            }

        private:
            std::uint64_t count(const YAML::Node& parent, const std::string_view key, const std::string_view path) const
            {
                return static_cast<std::uint64_t>(integer(parent, key, path, 0, count_maximum));
            }

            void parse_geo_frame(const YAML::Node& node, sequence_manifest& manifest) const
            {
                const YAML::Node kind = member(node, "kind", "geo_frame.kind");
                manifest.geo_frame_kind = text(kind, "geo_frame.kind");
                if (manifest.geo_frame_kind != "local_enu")
                {
                    fail(
                        kind,
                        "geo_frame.kind",
                        std::format("'{}' isn't local_enu; adapters convert source frames", manifest.geo_frame_kind));
                }
                const YAML::Node origin = map(node, "origin", "geo_frame.origin");
                manifest.geo_frame_origin = geo::geodetic{
                    .latitude_deg = number(origin, "latitude_deg", "geo_frame.origin.latitude_deg", -90.0, 90.0),
                    .longitude_deg = number(origin, "longitude_deg", "geo_frame.origin.longitude_deg", -180.0, 180.0),
                    .height_m = number(origin, "height_m", "geo_frame.origin.height_m"),
                };
                if (const YAML::Node converted = node["converted_from"]; present(converted))
                {
                    map(converted, "geo_frame.converted_from");
                    manifest.converted_from_kind = text(converted, "kind", "geo_frame.converted_from.kind");
                }
            }

            void parse_products(const YAML::Node& node, sequence_manifest& manifest) const
            {
                // products: none, or a mapping of the provided products
                if (node.IsScalar() && node.Scalar() == "none")
                {
                    return;
                }
                for (const auto& item : map(node, "products"))
                {
                    const std::string name = text(item.first, "products");
                    const std::string path = std::format("products.{}", name);
                    if (std::ranges::find(product_names, name) == product_names.end())
                    {
                        fail(
                            item.first,
                            "products",
                            std::format("'{}' isn't poses, fused_points, labels, boxes or label_taxonomy", name));
                    }
                    map(item.second, path);
                    product entry{ .source = text(item.second, "source", path + ".source"), .caveats = {} };
                    if (const YAML::Node caveats = item.second["caveats"]; present(caveats))
                    {
                        for (const YAML::Node& caveat : sequence(caveats, path + ".caveats"))
                        {
                            entry.caveats.push_back(text(caveat, path + ".caveats"));
                        }
                    }
                    manifest.products.emplace(name, std::move(entry));
                }
            }

            stream_entry parse_stream(const YAML::Node& node, const std::string& path) const
            {
                map(node, path);
                stream_entry stream;
                stream.file = text(node, "file", path + ".file");
                stream.records = count(node, "records", path + ".records");
                stream.xxh3 = hash(node, "xxh3", path + ".xxh3");
                if (const YAML::Node rate = node["rate_hz"]; present(rate))
                {
                    stream.rate_hz = number(rate, path + ".rate_hz", 0.0);
                }
                const YAML::Node blob = node["blob"];
                const YAML::Node blob_hash = node["blob_xxh3"];
                if (present(blob) != present(blob_hash))
                {
                    fail(node, path, "has one of blob and blob_xxh3 without the other");
                }
                if (present(blob))
                {
                    stream.blob = text(blob, path + ".blob");
                    stream.blob_xxh3 = hash(node, "blob_xxh3", path + ".blob_xxh3");
                }
                if (const YAML::Node channels = node["channels"]; present(channels))
                {
                    for (const YAML::Node& channel : sequence(channels, path + ".channels"))
                    {
                        const std::string name = text(channel, path + ".channels");
                        if (std::ranges::find(lidar_channel_names, name) == lidar_channel_names.end())
                        {
                            fail(
                                channel,
                                path + ".channels",
                                std::format("'{}' isn't intensity, ring or time_offset", name));
                        }
                        stream.channels.push_back(name);
                    }
                }
                return stream;
            }
        };
    } // namespace

    std::string_view to_string(const split split) noexcept
    {
        switch (split)
        {
        case split::train:
            return "train";
        case split::test:
            return "test";
        case split::none:
            return "none";
        }
        return "unknown";
    }

    std::string hash_text(const std::uint64_t hash)
    {
        return std::format("{:016x}", hash);
    }

    const stream_entry* sequence_manifest::find_stream(const std::string_view name) const noexcept
    {
        const auto found = streams.find(name);
        return found != streams.end() ? &found->second : nullptr;
    }

    std::vector<file_entry> sequence_manifest::files() const
    {
        std::vector<file_entry> files;
        for (const auto& [name, stream] : streams)
        {
            files.push_back({ .file = stream.file, .xxh3 = stream.xxh3 });
            if (stream.blob)
            {
                files.push_back({ .file = *stream.blob, .xxh3 = stream.blob_xxh3.value_or(0) });
            }
        }
        if (rig)
        {
            files.push_back(*rig);
        }
        if (boxes)
        {
            files.push_back(boxes->file);
        }
        if (pointcloud)
        {
            files.push_back(pointcloud->file);
        }
        std::ranges::stable_sort(files, {}, &file_entry::file);
        return files;
    }

    std::uint64_t sequence_manifest::computed_content_hash() const
    {
        std::vector<std::string> hashes;
        for (const file_entry& file : files())
        {
            hashes.push_back(hash_text(file.xxh3));
        }
        std::ranges::sort(hashes);
        std::string text;
        for (const std::string& hash : hashes)
        {
            text += hash;
        }
        return XXH3_64bits(text.data(), text.size());
    }

    result<sequence_manifest> parse_sequence_manifest(const std::string_view text, const std::string_view source)
    {
        try
        {
            return manifest_parser{ source }.parse(std::string{ text });
        }
        catch (const avis::detail::yaml_failure& failure)
        {
            return std::unexpected(failure.error);
        }
        catch (const YAML::Exception& exception)
        {
            return std::unexpected(make_error(
                dataset_error_kind::pack_invalid,
                std::format("{}: isn't a sequence pack manifest: {}", source, exception.what())));
        }
    }

    result<sequence_pack> open_sequence_pack(const std::filesystem::path& directory)
    {
        result<std::string> text = detail::read_text(directory / sequence_manifest_file_name);
        if (!text)
        {
            return std::unexpected(std::move(text.error()));
        }
        result<sequence_manifest> manifest = parse_sequence_manifest(*text, sequence_manifest_file_name);
        if (!manifest)
        {
            return std::unexpected(std::move(manifest.error()));
        }

        sequence_pack pack{ .directory = directory, .manifest = std::move(*manifest), .rig = std::nullopt };
        if (pack.manifest.rig)
        {
            result<dataset::rig> rig = read_rig(pack.path(pack.manifest.rig->file));
            if (!rig)
            {
                return std::unexpected(std::move(rig.error()));
            }
            pack.rig = std::move(*rig);
        }
        return pack;
    }

    result<void> check_hashes(const sequence_pack& pack)
    {
        std::vector<std::string> problems;
        for (const file_entry& file : pack.manifest.files())
        {
            result<io::mapped_file> mapping = io::mapped_file::open(pack.path(file.file));
            if (!mapping)
            {
                return std::unexpected(std::move(mapping.error()));
            }
            const auto bytes = mapping->bytes();
            const std::uint64_t hash = XXH3_64bits(bytes.data(), bytes.size());
            if (hash != file.xxh3)
            {
                problems.push_back(
                    std::format("{}: xxh3 {}, the manifest says {}", file.file, hash_text(hash), hash_text(file.xxh3)));
            }
        }
        const std::uint64_t content_hash = pack.manifest.computed_content_hash();
        if (content_hash != pack.manifest.content_hash)
        {
            problems.push_back(
                std::format(
                    "content_hash: {} from the file hashes, the manifest says {}",
                    hash_text(content_hash),
                    hash_text(pack.manifest.content_hash)));
        }
        if (problems.empty())
        {
            return {};
        }
        std::string message =
            std::format("{}: the files don't match the manifest:", pack.directory.filename().string());
        for (const std::string& problem : problems)
        {
            message += std::format("\n- {}", problem);
        }
        return std::unexpected(make_error(dataset_error_kind::hash_mismatch, std::move(message)));
    }

    verify_hashes_sender verify_hashes(const sequence_pack& pack) noexcept
    {
        return verify_hashes_sender{ pack };
    }
} // namespace avis::dataset
