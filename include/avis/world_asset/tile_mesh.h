#ifndef AVIS_WORLD_ASSET_TILE_MESH_H
#define AVIS_WORLD_ASSET_TILE_MESH_H

// World tiles (docs/design/04a-mesh-world.md §2.3, §2.4, §3.5; 05 §5.1): a stored tile loaded from its pack, its
// conversion into the run frame, and the welding of neighbours' borders. These are the pure parts of the World's tile
// residency, shared with the Workbench and the tests; residency itself, BVHs and acceleration structures are the
// World's (task 19).
//
// - load_tile reads a tile's .glb through the asset cache's glTF import with the AVIS_face_attributes handler, checks
//   its xxh3 against the index, and keeps the mesh in its anchor frame: an f64 origin and f32 vertices relative to it,
//   z up (the importer turns glTF's y up into z up once, 00 §4.1).
// - to_run_frame is the one coordinate conversion between storage and simulation (04a §2.4): f32 run-frame vertices
//   from one f64 rigid transform per anchor.
// - weld_borders snaps the border vertices that neighbouring tiles share to one position, so no cracks open.

#include "avis/error.h"
#include "avis/geo/cell_id.h"
#include "avis/geo/frames.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/assets/gltf.h"
#include "avis/scene/bounds.h"
#include "avis/sender_of.h"
#include "avis/world_asset/class_table.h"
#include "avis/world_asset/face_attributes.h"
#include "avis/world_asset/tile_index.h"

#include <Eigen/Dense>
#include <stdexec/execution.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <utility>
#include <vector>

namespace avis::world_asset
{
    class world_asset_pack;

    // A stored tile as loaded: z up in its anchor frame. Every glTF mesh node of the file is merged into one triangle
    // list, in node order and then primitive order, with the node transforms applied, so face i is the file's
    // triangle i in that order. Texture coordinates come with the textures (task 22).
    struct tile_mesh
    {
        geo::cell_id tile; // the cell the mesh covers; its level is the LOD
        std::uint8_t lod = geo::leaf_level;
        std::uint32_t cell_version = 0;
        geo::cell_id anchor;
        std::uint64_t gltf_hash = 0; // the stored file's xxh3, as the index has it
        Eigen::Vector3d origin = Eigen::Vector3d::Zero(); // the tile origin in the anchor frame

        std::vector<Eigen::Vector3f> positions; // relative to origin, in the anchor frame's axes
        std::vector<Eigen::Vector3f> normals; // unit, one per vertex (the importer makes flat ones when missing)
        std::vector<std::uint32_t> indices; // three per face
        face_attributes faces; // one element per face

        [[nodiscard]] std::size_t face_count() const noexcept
        {
            return indices.size() / 3;
        }

        friend bool operator==(const tile_mesh&, const tile_mesh&) = default;
    };

    namespace detail
    {
        // Copies the loaded set's meshes out of the cache into a tile_mesh for entry, then releases the set (also on
        // failure). tile_invalid when the file has no mesh, a primitive isn't triangles or lacks AVIS_face_attributes,
        // or the tile has more than 2³² vertices.
        result<tile_mesh> take_tile_mesh(
            scene::asset_cache& cache, const scene::gltf_asset_set& set, const tile_entry& entry) noexcept;

        // A load error in the world domain where one fits: a missing file is tile_missing, the importer's hash
        // mismatch is hash_mismatch, both naming the tile; others pass through
        avis::error tile_load_error(avis::error error, const tile_entry& entry) noexcept;

        template<class Receiver>
        class tile_load_operation
        {
            struct gltf_receiver
            {
                using receiver_concept = stdexec::receiver_tag;

                void set_value(scene::gltf_asset_set set) noexcept
                {
                    self->complete(std::move(set));
                }

                void set_error(avis::error error) noexcept
                {
                    stdexec::set_error(
                        std::move(self->receiver_), detail::tile_load_error(std::move(error), self->entry_));
                }

                void set_stopped() noexcept
                {
                    stdexec::set_stopped(std::move(self->receiver_));
                }

                stdexec::env_of_t<Receiver> get_env() const noexcept
                {
                    return stdexec::get_env(self->receiver_);
                }

                tile_load_operation* self;
            };

        public:
            using operation_state_concept = stdexec::operation_state_tag;

            tile_load_operation(
                Receiver receiver, scene::asset_cache& cache, scene::gltf_load_sender load, tile_entry entry) :
                receiver_{ std::move(receiver) },
                cache_{ &cache },
                entry_{ std::move(entry) },
                load_{ stdexec::connect(std::move(load), gltf_receiver{ this }) }
            {}

            tile_load_operation(const tile_load_operation&) = delete;
            tile_load_operation& operator=(const tile_load_operation&) = delete;

            void start() & noexcept
            {
                stdexec::start(load_);
            }

        private:
            void complete(scene::gltf_asset_set set) noexcept
            {
                result<tile_mesh> mesh = take_tile_mesh(*cache_, set, entry_);
                if (mesh)
                {
                    stdexec::set_value(std::move(receiver_), std::move(*mesh));
                }
                else
                {
                    stdexec::set_error(std::move(receiver_), std::move(mesh.error()));
                }
            }

            Receiver receiver_;
            scene::asset_cache* cache_;
            tile_entry entry_;
            stdexec::connect_result_t<scene::gltf_load_sender, gltf_receiver> load_;
        };
    } // namespace detail

    // Completes with set_value(tile_mesh), set_error(avis::error) or set_stopped(). Single-shot. The cache must
    // outlive the operation; the pack needn't.
    class tile_load_sender
    {
    public:
        using sender_concept = stdexec::sender_tag;
        using completion_signatures = avis::completions<tile_mesh>;

        template<stdexec::receiver Receiver>
        auto connect(Receiver receiver) && -> detail::tile_load_operation<Receiver>
        {
            return { std::move(receiver), *cache_, std::move(load_), std::move(entry_) };
        }

    private:
        friend tile_load_sender load_tile(scene::asset_cache&, const world_asset_pack&, const tile_entry&);

        tile_load_sender(scene::asset_cache& cache, scene::gltf_load_sender load, tile_entry entry) :
            cache_{ &cache },
            load_{ std::move(load) },
            entry_{ std::move(entry) }
        {}

        scene::asset_cache* cache_;
        scene::gltf_load_sender load_;
        tile_entry entry_;
    };

    static_assert(avis::sender_of<tile_load_sender, tile_mesh>);

    // Loads the tile of an entry of pack's index (pack.tile_path(entry)) with the class table's face attributes.
    // Fails with world_asset_error_kind:
    // - tile_missing when the file isn't there;
    // - hash_mismatch when its xxh3 isn't the entry's gltf_hash (checked before the file is parsed);
    // - tile_invalid and face_attributes_invalid for a file that isn't a tile (take_tile_mesh, read_face_attributes);
    // and with the importer's and the IO layer's errors otherwise.
    tile_load_sender load_tile(scene::asset_cache& cache, const world_asset_pack& pack, const tile_entry& entry);

    // The pinned tile covering tile at lod (tile_index::find). An index without one gives a sender that fails with
    // tile_missing.
    result<tile_load_sender>
        load_tile(scene::asset_cache& cache, const world_asset_pack& pack, geo::cell_id tile, std::uint8_t lod);

    // --- The run frame (04a §2.3, §2.4) ---

    // The edges of a tile a border vertex lies on: two for a corner
    enum class tile_edge : std::uint8_t
    {
        west = 1 << 0,
        east = 1 << 1,
        north = 1 << 2,
        south = 1 << 3
    };

    // A vertex on the tile's border, within border_tolerance_m of one of its border planes (04a §3.5)
    struct border_vertex
    {
        std::uint32_t vertex = 0;
        std::uint8_t edges = 0; // tile_edge bits

        [[nodiscard]] bool on(const tile_edge edge) const noexcept
        {
            return (edges & static_cast<std::uint8_t>(edge)) != 0;
        }

        friend bool operator==(const border_vertex&, const border_vertex&) = default;
    };

    // How far from a border plane a vertex counts as on the border, and how far apart two neighbours' copies of a
    // border vertex may be before weld_borders reports them (04a §3.5's writer snaps border vertices to their plane)
    inline constexpr double border_tolerance_m = 1e-3;

    // A tile in the run frame, as the World keeps it resident
    struct run_tile
    {
        geo::cell_id tile;
        std::uint8_t lod = geo::leaf_level;
        std::uint32_t cell_version = 0;
        geo::cell_id anchor;
        std::uint64_t gltf_hash = 0;

        std::vector<Eigen::Vector3f> positions; // run frame
        std::vector<Eigen::Vector3f> normals; // run frame, unit
        std::vector<std::uint32_t> indices; // three per face
        face_attributes faces;
        scene::aabb bounds; // of positions; empty for a tile without vertices
        std::vector<border_vertex> borders; // sorted by vertex

        [[nodiscard]] std::size_t face_count() const noexcept
        {
            return indices.size() / 3;
        }
    };

    // The tile in the run frame: each vertex is origin + position carried by anchor_to_run in f64, then rounded to f32
    // once; normals are rotated. Border vertices are found against the tile's border planes in ECEF (geo::
    // tile_border_planes), so the list doesn't depend on the run frame.
    run_tile to_run_frame(const tile_mesh& mesh, const geo::rigid_transform& anchor_to_run);

    // The same, with anchor_to_run(mesh.anchor, frame.anchor)
    run_tile to_run_frame(const tile_mesh& mesh, const geo::run_frame& frame);

    // A border vertex whose neighbour has no copy of it within the tolerance: a data warning (a crack)
    struct weld_warning
    {
        geo::cell_id tile;
        std::uint32_t vertex = 0;
        geo::cell_id neighbour;
        double distance_m = 0.0; // to the neighbour's nearest border vertex on the shared edge or corner

        friend bool operator==(const weld_warning&, const weld_warning&) = default;
    };

    struct weld_report
    {
        std::size_t welded_vertices = 0; // border vertices that share their position with a neighbour's copy
        std::size_t moved_vertices = 0; // those of them whose position changed
        std::vector<weld_warning> warnings; // sorted by tile, then vertex
    };

    // Welds the borders of neighbouring tiles of the same level (tiles that share an edge or a corner): each border
    // vertex is matched to the nearest border vertex of the neighbour on that edge or corner; matches within
    // tolerance_m are snapped to one position, the copy in the tile with the lowest id (then the lowest vertex index),
    // and the rest are reported. The bounds of the tiles that changed are recomputed. Deterministic: the result
    // doesn't depend on the order of `tiles`. Tiles of different levels, and two entries of the same tile, aren't
    // neighbours.
    weld_report weld_borders(std::span<run_tile> tiles, double tolerance_m = border_tolerance_m);
} // namespace avis::world_asset

#endif
