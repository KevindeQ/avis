#include "avis/world_asset/tile_mesh.h"

#include "avis/io/error.h"
#include "avis/scene/assets/mesh_builder.h"
#include "avis/scene/error.h"
#include "avis/world_asset/error.h"
#include "avis/world_asset/world_asset_pack.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <numeric>
#include <string>
#include <tuple>

namespace avis::world_asset
{
    namespace
    {
        std::string utf8(const std::filesystem::path& path)
        {
            const std::u8string text = path.u8string();
            return std::string{ text.begin(), text.end() };
        }

        std::string describe(const tile_entry& entry)
        {
            return std::format(
                "tile {} (LOD {}, cell version {})", entry.tile.to_string(), entry.lod, entry.cell_version);
        }

        result<tile_mesh>
            build_tile_mesh(scene::asset_cache& cache, const scene::gltf_asset_set& set, const tile_entry& entry)
        {
            const auto invalid = [&](const std::string_view message)
            {
                return std::unexpected(make_error(
                    world_asset_error_kind::tile_invalid,
                    std::format("{} '{}': {}", describe(entry), utf8(set.path), message)));
            };

            tile_mesh mesh;
            mesh.tile = entry.tile;
            mesh.lod = entry.lod;
            mesh.cell_version = entry.cell_version;
            mesh.anchor = entry.anchor;
            mesh.gltf_hash = entry.gltf_hash;
            mesh.origin = entry.origin;

            // Nodes come parents first, so one pass gives every node's transform in the file's root frame
            std::vector<Eigen::Affine3f> transforms(set.nodes.size(), Eigen::Affine3f::Identity());
            for (std::size_t at = 0; at < set.nodes.size(); ++at)
            {
                const scene::gltf_node& node = set.nodes[at];
                const Eigen::Affine3f local = node.local.to_affine();
                transforms[at] = node.parent < 0 ? local : transforms[static_cast<std::size_t>(node.parent)] * local;
            }

            bool any_mesh = false;
            for (std::size_t at = 0; at < set.nodes.size(); ++at)
            {
                const scene::gltf_node& node = set.nodes[at];
                if (!node.mesh.valid())
                {
                    continue;
                }
                const auto found = std::ranges::find(set.meshes, node.mesh);
                const scene::versioned_mesh current = cache.current(node.mesh);
                if (found == set.meshes.end() || current.data == nullptr)
                {
                    return invalid(std::format("node '{}' refers to a mesh that isn't loaded", node.name));
                }
                const auto mesh_index = static_cast<std::size_t>(found - set.meshes.begin());
                const scene::mesh_data& data = *current.data;
                if (data.topology != scene::mesh_topology::triangles)
                {
                    return invalid(std::format("mesh {} doesn't have triangles", mesh_index));
                }
                any_mesh = true;

                const Eigen::Affine3f& transform = transforms[at];
                const bool identity = transform.matrix().isIdentity(0.0f);
                const Eigen::Matrix3f normal_matrix = transform.linear().inverse().transpose();
                const bool has_normals = static_cast<bool>(data.attributes & scene::vertex_attribute::normal) &&
                                         data.normals.size() == data.positions.size();

                for (std::size_t primitive_index = 0; primitive_index < data.primitives.size(); ++primitive_index)
                {
                    const scene::mesh_primitive& primitive = data.primitives[primitive_index];
                    const std::shared_ptr<const face_attributes> faces =
                        set.extension<face_attributes>(face_attributes_extension, mesh_index, primitive_index);
                    if (faces == nullptr)
                    {
                        return invalid(
                            std::format(
                                "mesh {}, primitive {} has no {}",
                                mesh_index,
                                primitive_index,
                                face_attributes_extension));
                    }
                    const std::size_t corners =
                        primitive.index_count != 0 ? primitive.index_count : primitive.vertex_count;
                    const std::size_t triangles = corners / 3;
                    if (faces->size() != triangles)
                    {
                        return invalid(
                            std::format(
                                "mesh {}, primitive {} has {} triangles and {} face attributes",
                                mesh_index,
                                primitive_index,
                                triangles,
                                faces->size()));
                    }
                    const std::size_t base = mesh.positions.size();
                    if (base + primitive.vertex_count > std::numeric_limits<std::uint32_t>::max())
                    {
                        return invalid("it has more than 2³² vertices");
                    }

                    for (std::uint32_t vertex = 0; vertex < primitive.vertex_count; ++vertex)
                    {
                        const std::size_t source = std::size_t{ primitive.vertex_first } + vertex;
                        const Eigen::Vector3f& position = data.positions[source];
                        mesh.positions.push_back(identity ? position : Eigen::Vector3f{ transform * position });
                        Eigen::Vector3f normal =
                            has_normals ? scene::decode_octahedral(data.normals[source]) : Eigen::Vector3f::UnitZ();
                        if (!identity)
                        {
                            normal = (normal_matrix * normal).normalized();
                        }
                        mesh.normals.push_back(normal);
                    }
                    const auto first = static_cast<std::uint32_t>(base);
                    if (primitive.index_count != 0)
                    {
                        for (std::size_t corner = 0; corner < triangles * 3; ++corner)
                        {
                            mesh.indices.push_back(first + data.indices[primitive.index_first + corner]);
                        }
                    }
                    else
                    {
                        for (std::uint32_t corner = 0; corner < triangles * 3; ++corner)
                        {
                            mesh.indices.push_back(first + corner);
                        }
                    }
                    mesh.faces.classes.insert(mesh.faces.classes.end(), faces->classes.begin(), faces->classes.end());
                    mesh.faces.materials.insert(
                        mesh.faces.materials.end(), faces->materials.begin(), faces->materials.end());
                    mesh.faces.reflectivity.insert(
                        mesh.faces.reflectivity.end(), faces->reflectivity.begin(), faces->reflectivity.end());
                    mesh.faces.flags.insert(mesh.faces.flags.end(), faces->flags.begin(), faces->flags.end());
                }
            }
            if (!any_mesh)
            {
                return invalid("it has no mesh");
            }
            return mesh;
        }
    } // namespace

    namespace detail
    {
        result<tile_mesh> take_tile_mesh(
            scene::asset_cache& cache, const scene::gltf_asset_set& set, const tile_entry& entry) noexcept
        {
            result<tile_mesh> mesh;
            try
            {
                mesh = build_tile_mesh(cache, set, entry);
            }
            catch (...)
            {
                mesh = std::unexpected(avis::make_error(std::current_exception()));
            }
            cache.release_all(set);
            return mesh;
        }

        avis::error tile_load_error(avis::error error, const tile_entry& entry) noexcept
        {
            try
            {
                if (io::is_error(error, io::error_kind::not_found))
                {
                    return make_error(
                        world_asset_error_kind::tile_missing,
                        std::format("{}: its file isn't there ({})", describe(entry), error.message));
                }
                if (scene::is_error(error, scene::error_kind::gltf_hash_mismatch))
                {
                    return make_error(
                        world_asset_error_kind::hash_mismatch,
                        std::format("{}: the file doesn't match the index ({})", describe(entry), error.message));
                }
            }
            catch (...)
            {
                // Out of memory for the message: the original error is still right
            }
            return error;
        }
    } // namespace detail

    tile_load_sender load_tile(scene::asset_cache& cache, const world_asset_pack& pack, const tile_entry& entry)
    {
        scene::gltf_extension_handlers handlers;
        add_face_attributes_handler(handlers);
        return { cache, cache.load_gltf(pack.tile_path(entry), std::move(handlers), entry.gltf_hash), entry };
    }

    result<tile_load_sender> load_tile(
        scene::asset_cache& cache, const world_asset_pack& pack, const geo::cell_id tile, const std::uint8_t lod)
    {
        const std::optional<tile_entry> entry = pack.index().find(tile, lod);
        if (!entry)
        {
            return std::unexpected(make_error(
                world_asset_error_kind::tile_missing,
                std::format(
                    "world '{}' has no tile covering {} at LOD {}", pack.manifest().world_id, tile.to_string(), lod)));
        }
        return load_tile(cache, pack, *entry);
    }

    // ---- the run frame ----

    namespace
    {
        // Which of the tile's edges a point lies on, within border_tolerance_m of the plane and inside the others
        std::uint8_t edges_of(const Eigen::Vector3d& ecef, const std::array<geo::border_plane, 4>& planes) noexcept
        {
            // tile_border_planes: west, east, north, south. A meridian plane's distance is positive to its west, a
            // parallel plane's to its south.
            const std::array<double, 4> distance{ planes[0].signed_distance(ecef),
                                                  planes[1].signed_distance(ecef),
                                                  planes[2].signed_distance(ecef),
                                                  planes[3].signed_distance(ecef) };
            const double tolerance = border_tolerance_m;
            const bool inside = distance[0] <= tolerance && distance[1] >= -tolerance && distance[2] >= -tolerance &&
                                distance[3] <= tolerance;
            if (!inside)
            {
                return 0;
            }
            std::uint8_t edges = 0;
            constexpr std::array<tile_edge, 4> order{
                tile_edge::west, tile_edge::east, tile_edge::north, tile_edge::south
            };
            for (std::size_t at = 0; at < order.size(); ++at)
            {
                if (std::abs(distance[at]) <= tolerance)
                {
                    edges |= static_cast<std::uint8_t>(order[at]);
                }
            }
            return edges;
        }

        void compute_bounds(run_tile& tile) noexcept
        {
            tile.bounds = {};
            for (const Eigen::Vector3f& position : tile.positions)
            {
                tile.bounds.extend(position);
            }
        }
    } // namespace

    run_tile to_run_frame(const tile_mesh& mesh, const geo::rigid_transform& anchor_to_run)
    {
        run_tile tile;
        tile.tile = mesh.tile;
        tile.lod = mesh.lod;
        tile.cell_version = mesh.cell_version;
        tile.anchor = mesh.anchor;
        tile.gltf_hash = mesh.gltf_hash;
        tile.indices = mesh.indices;
        tile.faces = mesh.faces;

        const geo::rigid_transform anchor_to_ecef = geo::anchor_frame(mesh.anchor);
        const std::array<geo::border_plane, 4> planes = geo::tile_border_planes(mesh.tile);
        const Eigen::Matrix3d rotation = anchor_to_run.rotation_matrix();

        tile.positions.reserve(mesh.positions.size());
        tile.normals.reserve(mesh.normals.size());
        for (std::size_t at = 0; at < mesh.positions.size(); ++at)
        {
            const Eigen::Vector3d in_anchor = mesh.origin + mesh.positions[at].cast<double>();
            const Eigen::Vector3f in_run = anchor_to_run.apply(in_anchor).cast<float>();
            tile.positions.push_back(in_run);
            tile.bounds.extend(in_run);
            if (const std::uint8_t edges = edges_of(anchor_to_ecef.apply(in_anchor), planes); edges != 0)
            {
                tile.borders.push_back({ static_cast<std::uint32_t>(at), edges });
            }
        }
        for (const Eigen::Vector3f& normal : mesh.normals)
        {
            tile.normals.push_back((rotation * normal.cast<double>()).normalized().cast<float>());
        }
        return tile;
    }

    run_tile to_run_frame(const tile_mesh& mesh, const geo::run_frame& frame)
    {
        return to_run_frame(mesh, geo::anchor_to_run(mesh.anchor, frame.anchor));
    }

    // ---- welding ----

    namespace
    {
        // An edge or a corner of the level's grid: a meridian edge is the west edge of cell (x, y), a parallel edge
        // its north edge, a corner its north-west corner
        struct border_key
        {
            std::uint8_t level = 0;
            std::uint8_t kind = 0; // 0 meridian edge, 1 parallel edge, 2 corner
            std::uint64_t x = 0;
            std::uint64_t y = 0;

            auto operator<=>(const border_key&) const = default;
        };

        struct border_reference
        {
            border_key key;
            std::uint64_t tile_value = 0; // the tile's id, which orders the tiles
            std::size_t tile = 0; // into the span
            std::uint32_t vertex = 0;
            std::size_t node = 0; // into the union-find

            auto order() const noexcept
            {
                return std::tie(key, tile_value, tile, vertex);
            }
        };

        class union_find
        {
        public:
            explicit union_find(const std::size_t size) : parent_(size)
            {
                std::iota(parent_.begin(), parent_.end(), std::size_t{ 0 });
            }

            std::size_t find(std::size_t node) noexcept
            {
                while (parent_[node] != node)
                {
                    parent_[node] = parent_[parent_[node]];
                    node = parent_[node];
                }
                return node;
            }

            void unite(const std::size_t first, const std::size_t second) noexcept
            {
                const std::size_t a = find(first);
                const std::size_t b = find(second);
                if (a != b)
                {
                    parent_[std::max(a, b)] = std::min(a, b);
                }
            }

        private:
            std::vector<std::size_t> parent_;
        };

        double distance(const run_tile& first, const std::uint32_t a, const run_tile& second, const std::uint32_t b)
        {
            return (first.positions[a].cast<double>() - second.positions[b].cast<double>()).norm();
        }
    } // namespace

    weld_report weld_borders(const std::span<run_tile> tiles, const double tolerance_m)
    {
        // Every border vertex under each edge and corner it lies on
        std::vector<border_reference> references;
        std::vector<std::pair<std::size_t, std::uint32_t>> nodes; // node → (tile, vertex)
        for (std::size_t tile_at = 0; tile_at < tiles.size(); ++tile_at)
        {
            const run_tile& tile = tiles[tile_at];
            const std::uint8_t level = tile.tile.level();
            const std::uint64_t columns = std::uint64_t{ 1 } << level;
            const std::uint64_t x = tile.tile.x();
            const std::uint64_t y = tile.tile.y();
            const std::uint64_t east = (x + 1) % columns; // columns wrap at the antimeridian
            for (const border_vertex& border : tile.borders)
            {
                const std::size_t node = nodes.size();
                nodes.emplace_back(tile_at, border.vertex);
                const auto add = [&](const std::uint8_t kind, const std::uint64_t key_x, const std::uint64_t key_y)
                {
                    references.push_back(
                        { { level, kind, key_x, key_y }, tile.tile.value(), tile_at, border.vertex, node });
                };
                const bool west_edge = border.on(tile_edge::west);
                const bool east_edge = border.on(tile_edge::east);
                const bool north_edge = border.on(tile_edge::north);
                const bool south_edge = border.on(tile_edge::south);
                if (west_edge)
                {
                    add(0, x, y);
                }
                if (east_edge)
                {
                    add(0, east, y);
                }
                if (north_edge)
                {
                    add(1, x, y);
                }
                if (south_edge)
                {
                    add(1, x, y + 1);
                }
                if (west_edge && north_edge)
                {
                    add(2, x, y);
                }
                if (east_edge && north_edge)
                {
                    add(2, east, y);
                }
                if (west_edge && south_edge)
                {
                    add(2, x, y + 1);
                }
                if (east_edge && south_edge)
                {
                    add(2, east, y + 1);
                }
            }
        }
        std::ranges::sort(references, {}, [](const border_reference& reference) { return reference.order(); });

        // Match each vertex to the nearest of every other tile under the same key, both ways
        union_find groups{ nodes.size() };
        std::map<std::tuple<std::uint64_t, std::size_t, std::uint32_t, std::uint64_t>, weld_warning> warnings;
        for (std::size_t first = 0; first < references.size();)
        {
            std::size_t last = first;
            while (last < references.size() && references[last].key == references[first].key)
            {
                ++last;
            }
            // [first, last) is one key, ordered by tile; split it into the tiles' runs
            std::vector<std::pair<std::size_t, std::size_t>> runs;
            for (std::size_t at = first; at < last;)
            {
                std::size_t end = at;
                while (end < last && references[end].tile == references[at].tile)
                {
                    ++end;
                }
                runs.emplace_back(at, end);
                at = end;
            }
            for (const auto& [from_first, from_last] : runs)
            {
                for (const auto& [to_first, to_last] : runs)
                {
                    const border_reference& from_tile = references[from_first];
                    const border_reference& to_tile = references[to_first];
                    if (from_tile.tile_value == to_tile.tile_value)
                    {
                        continue; // the same tile, or two entries of it
                    }
                    const run_tile& source = tiles[from_tile.tile];
                    const run_tile& target = tiles[to_tile.tile];
                    for (std::size_t from = from_first; from < from_last; ++from)
                    {
                        std::size_t nearest = to_first;
                        double nearest_distance = std::numeric_limits<double>::infinity();
                        for (std::size_t to = to_first; to < to_last; ++to)
                        {
                            const double d = distance(source, references[from].vertex, target, references[to].vertex);
                            if (d < nearest_distance)
                            {
                                nearest = to;
                                nearest_distance = d;
                            }
                        }
                        if (nearest_distance <= tolerance_m)
                        {
                            groups.unite(references[from].node, references[nearest].node);
                            continue;
                        }
                        const auto key = std::tuple{
                            from_tile.tile_value, from_tile.tile, references[from].vertex, to_tile.tile_value
                        };
                        const auto [warning, inserted] = warnings.try_emplace(
                            key, weld_warning{ source.tile, references[from].vertex, target.tile, nearest_distance });
                        if (!inserted)
                        {
                            warning->second.distance_m = std::min(warning->second.distance_m, nearest_distance);
                        }
                    }
                }
            }
            first = last;
        }

        // Each group takes the position of its member in the lowest tile id, then the lowest vertex
        std::vector<std::size_t> representative(nodes.size(), std::numeric_limits<std::size_t>::max());
        std::vector<std::size_t> group_size(nodes.size(), 0);
        const auto rank = [&](const std::size_t node)
        {
            const auto [tile, vertex] = nodes[node];
            return std::tuple{ tiles[tile].tile.value(), tile, vertex };
        };
        for (std::size_t node = 0; node < nodes.size(); ++node)
        {
            const std::size_t root = groups.find(node);
            ++group_size[root];
            if (representative[root] == std::numeric_limits<std::size_t>::max() ||
                rank(node) < rank(representative[root]))
            {
                representative[root] = node;
            }
        }

        weld_report report;
        std::vector<bool> changed(tiles.size(), false);
        for (std::size_t node = 0; node < nodes.size(); ++node)
        {
            const std::size_t root = groups.find(node);
            if (group_size[root] < 2)
            {
                continue;
            }
            ++report.welded_vertices;
            const auto [tile, vertex] = nodes[node];
            const auto [source_tile, source_vertex] = nodes[representative[root]];
            const Eigen::Vector3f position = tiles[source_tile].positions[source_vertex];
            if (tiles[tile].positions[vertex] != position)
            {
                tiles[tile].positions[vertex] = position;
                changed[tile] = true;
                ++report.moved_vertices;
            }
        }
        for (std::size_t tile = 0; tile < tiles.size(); ++tile)
        {
            if (changed[tile])
            {
                compute_bounds(tiles[tile]);
            }
        }

        report.warnings.reserve(warnings.size());
        for (auto& [key, warning] : warnings)
        {
            report.warnings.push_back(warning); // the map's order: tile, entry, vertex, neighbour
        }
        return report;
    }
} // namespace avis::world_asset
