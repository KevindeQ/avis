#include "world/vehicle_registration.h"

#include "avis/scene/assets/asset_cache.h"
#include "avis/threading/parallel_helpers.h"
#include "avis/world_asset/manifest.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <fstream>
#include <map>
#include <system_error>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        std::string utf8(const std::filesystem::path& path)
        {
            const std::u8string text = path.generic_u8string();
            return { reinterpret_cast<const char*>(text.data()), text.size() };
        }

        // The file the bytes are imported from: written once, named by their hash
        result<std::filesystem::path>
            write_mesh_file(const std::span<const std::uint8_t> bytes, const std::filesystem::path& directory)
        {
            const auto as_bytes = std::as_bytes(bytes);
            const bool binary =
                bytes.size() >= 4 && bytes[0] == 'g' && bytes[1] == 'l' && bytes[2] == 'T' && bytes[3] == 'F';
            const std::filesystem::path path =
                directory / std::format("{:016x}{}", world_asset::manifest_hash(as_bytes), binary ? ".glb" : ".gltf");

            std::error_code failure;
            if (std::filesystem::is_regular_file(path, failure) &&
                std::filesystem::file_size(path, failure) == bytes.size())
            {
                return path;
            }
            std::filesystem::create_directories(directory, failure);
            const std::filesystem::path partial = std::filesystem::path{ path }.concat(".partial");
            {
                std::ofstream file{ partial, std::ios::binary | std::ios::trunc };
                file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
                if (!file)
                {
                    return std::unexpected{ make_error(
                        generic_error_kind::invalid_configuration,
                        std::format("couldn't write the vehicle mesh to {}", utf8(partial))) };
                }
            }
            std::filesystem::rename(partial, path, failure);
            if (failure)
            {
                return std::unexpected{ make_error(
                    generic_error_kind::invalid_configuration,
                    std::format("couldn't write the vehicle mesh to {}: {}", utf8(path), failure.message())) };
            }
            return path;
        }

        // Every node's triangles in the file's root frame (as tile_mesh does for tiles)
        result<vehicle_mesh> flatten(scene::asset_cache& cache, const scene::gltf_asset_set& set)
        {
            vehicle_mesh mesh;
            std::vector<Eigen::Affine3f> transforms(set.nodes.size(), Eigen::Affine3f::Identity());
            for (std::size_t at = 0; at < set.nodes.size(); ++at)
            {
                const scene::gltf_node& node = set.nodes[at];
                const Eigen::Affine3f local = node.local.to_affine();
                transforms[at] = node.parent < 0 ? local : transforms[static_cast<std::size_t>(node.parent)] * local;
            }
            for (std::size_t at = 0; at < set.nodes.size(); ++at)
            {
                const scene::gltf_node& node = set.nodes[at];
                if (!node.mesh.valid())
                {
                    continue;
                }
                const scene::versioned_mesh current = cache.current(node.mesh);
                if (current.data == nullptr || current.data->topology != scene::mesh_topology::triangles)
                {
                    continue; // lines and points have no surface
                }
                const scene::mesh_data& data = *current.data;
                for (const scene::mesh_primitive& primitive : data.primitives)
                {
                    const std::size_t corners =
                        primitive.index_count != 0 ? primitive.index_count : primitive.vertex_count;
                    const auto first = static_cast<std::uint32_t>(mesh.positions.size());
                    for (std::uint32_t vertex = 0; vertex < primitive.vertex_count; ++vertex)
                    {
                        const Eigen::Vector3f position =
                            transforms[at] * data.positions[std::size_t{ primitive.vertex_first } + vertex];
                        mesh.positions.push_back(position);
                        mesh.bounds.extend(position);
                    }
                    for (std::size_t corner = 0; corner < corners / 3 * 3; ++corner)
                    {
                        mesh.indices.push_back(
                            first + (primitive.index_count != 0 ? data.indices[primitive.index_first + corner] :
                                                                  static_cast<std::uint32_t>(corner)));
                    }
                }
            }
            if (mesh.indices.empty())
            {
                return std::unexpected{ make_error(generic_error_kind::invalid_configuration, "it has no triangles") };
            }
            return mesh;
        }

        protocol::diagnostic error_at(std::string path, std::string message)
        {
            return { .severity = protocol::severity::error, .path = std::move(path), .message = std::move(message) };
        }

        std::string format_point(const Eigen::Vector3f& p)
        {
            return std::format("({:.3f}, {:.3f}, {:.3f})", p.x(), p.y(), p.z());
        }
    } // namespace

    result<vehicle_mesh> import_vehicle_mesh(
        scene::asset_cache& cache, const std::span<const std::uint8_t> bytes, const std::filesystem::path& directory)
    {
        if (bytes.empty())
        {
            return std::unexpected{ make_error(generic_error_kind::invalid_configuration, "the glTF file is empty") };
        }
        auto path = write_mesh_file(bytes, directory);
        if (!path)
        {
            return std::unexpected{ std::move(path).error() };
        }
        auto set = threading::sync_wait_result(cache.load_gltf(*path));
        if (!set)
        {
            return std::unexpected{ std::move(set).error() };
        }
        auto mesh = flatten(cache, *set);
        cache.release_all(*set);
        if (mesh)
        {
            mesh->hash = world_asset::manifest_hash(std::as_bytes(bytes));
        }
        return mesh;
    }

    std::optional<std::string> open_mesh_problem(const vehicle_mesh& mesh)
    {
        // Merge vertices at equal positions: a glTF file splits them where normals or UVs differ
        std::map<std::array<float, 3>, std::uint32_t> ids;
        std::vector<std::uint32_t> welded(mesh.positions.size());
        for (std::size_t at = 0; at < mesh.positions.size(); ++at)
        {
            const Eigen::Vector3f& p = mesh.positions[at];
            welded[at] = ids.try_emplace({ p.x(), p.y(), p.z() }, static_cast<std::uint32_t>(ids.size())).first->second;
        }
        std::vector<Eigen::Vector3f> positions(ids.size());
        for (const auto& [p, id] : ids)
        {
            positions[id] = { p[0], p[1], p[2] };
        }

        // Each directed edge once, and its reverse once
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> directed;
        for (std::size_t triangle = 0; triangle < mesh.triangle_count(); ++triangle)
        {
            const std::array corners{ welded[mesh.indices[3 * triangle]],
                                      welded[mesh.indices[3 * triangle + 1]],
                                      welded[mesh.indices[3 * triangle + 2]] };
            if (corners[0] == corners[1] || corners[1] == corners[2] || corners[2] == corners[0])
            {
                return std::format("triangle {} repeats a vertex", triangle);
            }
            for (std::size_t edge = 0; edge < 3; ++edge)
            {
                ++directed[{ corners[edge], corners[(edge + 1) % 3] }];
            }
        }
        for (const auto& [edge, count] : directed)
        {
            const auto reverse = directed.find({ edge.second, edge.first });
            const std::uint32_t back = reverse == directed.end() ? 0 : reverse->second;
            if (count == 1 && back == 1)
            {
                continue;
            }
            const std::string where = std::format(
                "the edge from {} to {}", format_point(positions[edge.first]), format_point(positions[edge.second]));
            const std::uint32_t total = count + back;
            if (total == 1)
            {
                return where + " has a triangle on one side only: the mesh has a hole";
            }
            if (total == 2)
            {
                return where + " runs the same way in its two triangles: the faces aren't oriented consistently";
            }
            return std::format("{} is shared by {} triangles", where, total);
        }
        return std::nullopt;
    }

    registration_outcome register_vehicle_meshes(
        const wh::register_vehicle_request& request, scene::asset_cache& cache, const registration_settings& settings)
    {
        registration_outcome outcome;
        const std::string path = request.host_id + ".vehicle";
        const auto refuse = [&](std::string field, std::string message)
        {
            outcome.reply.status = wh::register_status::invalid_mesh;
            outcome.reply.diagnostics.push_back(error_at(path + "." + field, std::move(message)));
            return std::move(outcome);
        };

        auto contact = import_vehicle_mesh(cache, request.contact_mesh, settings.mesh_directory);
        if (!contact)
        {
            return refuse("contact_mesh", std::format("doesn't import: {}", contact.error().message));
        }
        if (contact->triangle_count() > settings.contact_mesh_budget)
        {
            return refuse(
                "contact_mesh",
                std::format(
                    "has {} triangles, more than the contact-mesh budget of {}",
                    contact->triangle_count(),
                    settings.contact_mesh_budget));
        }
        if (const auto problem = open_mesh_problem(*contact))
        {
            return refuse("contact_mesh", "isn't closed: " + *problem);
        }

        registered_vehicle vehicle{ .display_hash = contact->hash, .privileged = request.privileged };
        if (request.display_model)
        {
            auto display = import_vehicle_mesh(cache, *request.display_model, settings.mesh_directory);
            if (!display)
            {
                return refuse("display_model", std::format("doesn't import: {}", display.error().message));
            }
            vehicle.display_bounds = display->bounds;
            vehicle.display_hash = display->hash;
            const Eigen::Vector3f low = (display->bounds.minimum - contact->bounds.minimum).cwiseAbs();
            const Eigen::Vector3f high = (display->bounds.maximum - contact->bounds.maximum).cwiseAbs();
            const float difference = std::max(low.maxCoeff(), high.maxCoeff());
            if (difference > display_bounds_tolerance_m)
            {
                outcome.reply.diagnostics.push_back(
                    { .severity = protocol::severity::warning,
                      .path = path + ".display_model",
                      .message = std::format(
                          "its bounds differ from the contact mesh's by {:.3f} m, more than {:.2f} m: cameras and the "
                          "Workbench show a shape that lidar and contacts don't use",
                          difference,
                          display_bounds_tolerance_m) });
            }
        }

        vehicle.contact_bvh =
            std::make_shared<const geometry::mesh_bvh>(geometry::mesh_bvh::build(contact->positions, contact->indices));
        vehicle.contact_mesh = std::move(*contact);
        outcome.reply.status = wh::register_status::ok;
        outcome.vehicle = std::move(vehicle);
        return outcome;
    }
} // namespace avis::world
