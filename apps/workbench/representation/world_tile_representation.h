#ifndef AVIS_WORKBENCH_REPRESENTATION_WORLD_TILE_REPRESENTATION_H
#define AVIS_WORKBENCH_REPRESENTATION_WORLD_TILE_REPRESENTATION_H

// The world mesh (docs/design/12-workbench.md §12): for each world_tile entity the scene applier made from
// `world_tiles`, a LOD by its size on screen, loaded by hash from the tile cache and fetched from the World when the
// cache lacks it.
//
// - LOD: each `world_tiles` entry is one cell's mesh at the cell's level (02 §6.7), so a coarse LOD is the cell its
//   finer cells are under. From the coarsest cells down, a cell is drawn as its children (when it has any) while its
//   bounding sphere is over tile_split_pixels on screen: level 20 near, down to 17 far. View → World tiles' bias moves
//   the threshold a level at a time, and so does the budget (below). Without a view yet (no frame drawn), the
//   coarsest cells are drawn.
// - Loading: through the asset cache, on its IO context and parallel workers, with the AVIS_face_attributes handler
//   and the expected hash (world_asset::detail::take_tile_mesh gives the merged mesh). The drawn mesh gives each face
//   its own three vertices, coloured from the class table (untextured in milestone 1), lit, with the file's normals.
//   A drawn cell stays while a chosen cell above or below it is still loading, and the loaded ones under it wait, so
//   two levels never overlap; a chosen cell with nothing drawn in its place shows its bounds as a faint box.
// - Fetching: the missing tiles go to the tile fetcher in priority order: those in front of the view before those
//   behind, nearest first. Without a cache or a fetch function, only the boxes are drawn.
// - Placement: the drawn parts are children of the tile entity, whose transform is its anchor's anchor_to_run applied
//   to its origin (the scene applier's), so the mesh, in its anchor's axes relative to the origin, lands in the run
//   frame.
// - Debug colouring (View → World tiles): `filled` faces magenta and `changed` ones orange, over the class colours; and
//   for each actor whose `actor.height_offset` property is over 10 cm, a line from its box's bottom to the ground.
// - Budget: the tiles' meshes have their own (representation.world_tiles.budget_mib), apart from the dynamic
// geometry's.
//   Over it, every tile goes one level coarser, down to three, until the next `world_tiles`.
// - Meshes no tile draws are released at once; a tile wanted again is read from the cache.
//
// Threads: the simulation thread's. Loads and fetches complete elsewhere and wait for update().

#include "representation/helper_parts.h"
#include "representation/material_cache.h"
#include "representation/presentation_state.h"
#include "representation/shared_assets.h"
#include "world_tiles/tile_cache.h"
#include "world_tiles/tile_fetcher.h"

#include "avis/error.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/assets/gltf_extensions.h"
#include "avis/scene/assets/mesh_data.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/scene.h"
#include "avis/world_asset/face_attributes.h"
#include "avis/world_asset/tile_mesh.h"

#include <Eigen/Dense>
#include <exec/async_scope.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace avis::workbench::representation
{
    inline constexpr std::uint8_t finest_tile_lod = 20;
    inline constexpr std::uint8_t coarsest_tile_lod = 17;
    inline constexpr int maximum_tile_lod_bias = 3;

    // A tile over this size on screen (its bounding sphere's diameter) is drawn as its children
    inline constexpr float tile_split_pixels = 512.0f;

    // Above this, an actor's height offset is drawn with the debug colouring (D-225, world_asset::height_offset_flag_m)
    inline constexpr double height_offset_flag = 0.10;

    // The bounding sphere's diameter on screen, in pixels; infinite with the eye inside it
    float tile_screen_size(const Eigen::Vector3f& centre, float radius, const rendering::view_point& view) noexcept;

    // Whether a tile this size on screen is drawn as its children: over tile_split_pixels, halved for each level of
    // bias (doubled for each level of a negative one)
    bool split_tile(float screen_pixels, int bias) noexcept;

    // A face's colour, sRGB: its class's (lidar_label_color's, by class group), or with the debug colouring a filled
    // face's magenta and a changed face's orange
    std::array<std::uint8_t, 4>
        tile_face_color(world_asset::class_id class_id, std::uint8_t flags, bool debug) noexcept;

    // The drawn mesh of a loaded tile: three vertices per face, each face in its colour, with the tile's normals
    scene::mesh_data make_tile_mesh_data(const world_asset::tile_mesh& tile, bool debug);

    // Colours a mesh make_tile_mesh_data made again, for another debug setting
    void recolor_tile_mesh(scene::mesh_data& data, const world_asset::face_attributes& faces, bool debug);

    struct world_tile_statistics
    {
        std::size_t tiles = 0;
        std::size_t drawn = 0; // tiles with a mesh
        std::size_t loading = 0;
        std::size_t fetching = 0; // in flight and queued
        std::uint64_t bytes = 0; // the loaded meshes
        int budget_bias = 0; // 0, or the levels the budget took off

        friend bool operator==(const world_tile_statistics&, const world_tile_statistics&) = default;
    };

    class world_tile_representation
    {
    public:
        // Everything outlives this object. `cache` may be null: no tile then loads.
        world_tile_representation(
            scene::asset_cache& assets,
            material_cache& materials,
            const shared_assets& shared,
            world_tiles::tile_cache* cache);

        ~world_tile_representation(); // stops the loads and the fetches, waits for them and releases the meshes

        world_tile_representation(const world_tile_representation&) = delete;
        world_tile_representation& operator=(const world_tile_representation&) = delete;

        void set_fetch(world_tiles::tile_fetch fetch);

        // Every tile and every actor: LODs, loads, fetches, parts
        void update(scene::scene& scene, const presentation_state& state);

        // Whether some tile would want another LOD for this state
        bool view_changed(const scene::scene& scene, const presentation_state& state) const;

        // Loads or fetches are running: look again then
        bool busy() const noexcept;

        // The scene is going: forget its entities (the scene destroys the parts)
        void clear() noexcept;

        world_tile_statistics statistics() const noexcept;

        // For tests: whether a tile is chosen for the view, its parts (null when there's none)
        bool chosen(scene::entity tile) const;
        scene::entity mesh_part(scene::entity tile) const;
        scene::entity bounds_part(scene::entity tile) const;
        scene::entity height_marker(scene::entity actor) const;

    private:
        struct tile_state
        {
            bool chosen = false;
            scene::entity mesh_part = entt::null; // while its mesh is drawn
            scene::entity bounds_part = entt::null;
        };

        // A world_tile entity as the selection sees it
        struct cell
        {
            scene::entity tile = entt::null;
            std::uint64_t id = 0; // the cell
            std::uint8_t level = 0;
            std::uint64_t hash = 0;
            Eigen::Vector3f centre = Eigen::Vector3f::Zero(); // run frame
            float radius = 0.0f;
            std::vector<std::size_t> children; // indices into the cells
        };

        struct prepared_mesh
        {
            scene::mesh_data data;
            std::shared_ptr<const world_asset::face_attributes> faces;
            bool debug = false;
        };

        struct loaded_mesh
        {
            scene::mesh_handle mesh; // this object's reference
            std::shared_ptr<const world_asset::face_attributes> faces;
            std::uint64_t bytes = 0;
            bool debug = false;
        };

        using outcome = std::pair<std::uint64_t, result<prepared_mesh>>;

        // Every tile, with its children, and the roots (cells no other cell is above)
        void collect(const scene::scene& scene, std::vector<cell>& cells, std::vector<std::size_t>& roots) const;

        // The cells the state draws: indices into `cells`
        std::vector<std::size_t> choose(
            const std::vector<cell>& cells,
            const std::vector<std::size_t>& roots,
            const presentation_state& state) const;

        void take_loads(scene::scene& scene);
        void start_load(std::uint64_t hash, std::uint64_t tile_id, std::uint8_t lod, bool debug);
        void finish(std::uint64_t hash, result<prepared_mesh> prepared) noexcept;
        void show_mesh(scene::scene& scene, scene::entity tile, tile_state& state, std::uint64_t hash);
        void show_bounds(scene::scene& scene, scene::entity tile, tile_state& state);
        static void hide(scene::scene& scene, scene::entity& part);
        void update_markers(scene::scene& scene, bool debug);
        void release_unused(const std::unordered_set<std::uint64_t>& used);
        result<scene::mesh_handle> segment_mesh(scene::scene& scene);

        scene::asset_cache& assets_;
        material_cache& materials_;
        const shared_assets& shared_;
        world_tiles::tile_cache* cache_;
        std::unique_ptr<world_tiles::tile_fetcher> fetcher_;
        scene::gltf_extension_handlers handlers_;

        std::unordered_map<scene::entity, tile_state> tiles_;
        std::unordered_set<std::uint64_t> chosen_; // the cells of the last choice
        std::unordered_map<std::uint64_t, loaded_mesh> meshes_; // by hash
        std::unordered_set<std::uint64_t> loading_;
        std::unordered_set<std::uint64_t> failed_; // loads that failed: not tried again this session
        std::unordered_map<scene::entity, scene::entity> markers_; // actor → its height marker
        scene::mesh_handle segment_; // the markers' unit segment, made on first use
        int budget_bias_ = 0; // 0 to −3
        bool debug_ = false;

        std::mutex mutex_;
        std::vector<outcome> finished_;
        exec::async_scope loads_;
    };
} // namespace avis::workbench::representation

#endif
