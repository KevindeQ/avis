#include "avis/world_asset/tile_payload.h"

#include "avis/network/byte_views.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>

namespace avis::world_asset
{
    namespace
    {
        // passes() with the unknown class's id looked up once
        bool passes_with(
            const tile_filter filter,
            const class_id face_class,
            const double slope_deg,
            const class_table& table,
            const std::optional<class_id> unknown) noexcept
        {
            const bool gentle = slope_deg <= table.slope_limit_deg();
            const bool ground = gentle && (table.is_ground(face_class) || face_class == unknown);
            switch (filter)
            {
            case tile_filter::ground:
                return ground;
            case tile_filter::drivable:
                return gentle && table.is_drivable(face_class);
            case tile_filter::obstacle:
                return !ground;
            case tile_filter::all:
                return true;
            }
            return false;
        }

        std::optional<class_id> unknown_of(const class_table& table) noexcept
        {
            const class_info* unknown = table.find("unknown");
            return unknown != nullptr ? std::optional<class_id>{ unknown->id } : std::nullopt;
        }
    } // namespace

    double face_slope_deg(const Eigen::Vector3f& a, const Eigen::Vector3f& b, const Eigen::Vector3f& c) noexcept
    {
        const Eigen::Vector3d first = a.cast<double>();
        const Eigen::Vector3d normal = (b.cast<double>() - first).cross(c.cast<double>() - first);
        const double length = normal.norm();
        if (!(length > 0.0))
        {
            return 90.0;
        }
        return std::acos(std::clamp(normal.z() / length, -1.0, 1.0)) * (180.0 / std::numbers::pi);
    }

    bool passes(
        const tile_filter filter, const class_id face_class, const double slope_deg, const class_table& table) noexcept
    {
        return passes_with(filter, face_class, slope_deg, table, unknown_of(table));
    }

    network::protocol::world_host::tile_payload
        make_tile_payload(const tile_mesh& mesh, const tile_filter filter, const class_table& table)
    {
        const std::optional<class_id> unknown = unknown_of(table);
        const std::size_t faces = mesh.face_count();

        network::protocol::world_host::tile_payload payload;
        std::vector<bool> kept(faces, false);
        std::vector<bool> used(mesh.positions.size(), false);
        std::size_t kept_faces = 0;
        for (std::size_t face = 0; face < faces; ++face)
        {
            const std::uint32_t* corners = &mesh.indices[face * 3];
            const double slope =
                face_slope_deg(mesh.positions[corners[0]], mesh.positions[corners[1]], mesh.positions[corners[2]]);
            if (passes_with(filter, mesh.faces.classes[face], slope, table, unknown))
            {
                kept[face] = true;
                ++kept_faces;
                used[corners[0]] = true;
                used[corners[1]] = true;
                used[corners[2]] = true;
            }
        }

        // The used vertices in the tile's order
        constexpr std::uint32_t unused = std::numeric_limits<std::uint32_t>::max();
        std::vector<std::uint32_t> renumbered(mesh.positions.size(), unused);
        std::vector<Eigen::Vector3f> normals;
        for (std::size_t vertex = 0; vertex < mesh.positions.size(); ++vertex)
        {
            if (used[vertex])
            {
                renumbered[vertex] = static_cast<std::uint32_t>(payload.positions.size());
                payload.positions.push_back(mesh.positions[vertex]);
                normals.push_back(vertex < mesh.normals.size() ? mesh.normals[vertex] : Eigen::Vector3f::UnitZ());
            }
        }
        payload.normals = std::move(normals);

        payload.indices.reserve(kept_faces * 3);
        payload.face_class.reserve(kept_faces);
        payload.face_material.reserve(kept_faces);
        payload.face_filled.reserve(kept_faces);
        for (std::size_t face = 0; face < faces; ++face)
        {
            if (!kept[face])
            {
                continue;
            }
            for (std::size_t corner = 0; corner < 3; ++corner)
            {
                payload.indices.push_back(renumbered[mesh.indices[face * 3 + corner]]);
            }
            payload.face_class.push_back(mesh.faces.classes[face]);
            payload.face_material.push_back(mesh.faces.materials[face]);
            payload.face_filled.push_back(mesh.faces.filled(face) ? 1 : 0);
        }
        return payload;
    }

    result<std::vector<std::byte>>
        derive_tile_payload(const tile_mesh& mesh, const tile_filter filter, const class_table& table)
    {
        return network::to_bytes(make_tile_payload(mesh, filter, table));
    }

    result<std::string> tile_payload_key(
        const std::string_view world_id,
        const geo::cell_id tile,
        const std::uint8_t lod,
        const std::uint64_t hash,
        const tile_filter filter)
    {
        return network::keys::world_tile(world_id, tile.value(), lod, hash, filter);
    }

    result<std::string>
        tile_payload_key(const std::string_view world_id, const tile_mesh& mesh, const tile_filter filter)
    {
        return tile_payload_key(world_id, mesh.tile, mesh.lod, mesh.gltf_hash, filter);
    }
} // namespace avis::world_asset
