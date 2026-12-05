#include "representation/world_tile_representation.h"

#include "representation/lidar_representation.h"

#include "avis/geo/cell_id.h"
#include "avis/log.h"
#include "avis/scene/assets/mesh_builder.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/rendering.h"

#include <stdexec/execution.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

namespace avis::workbench::representation
{
    namespace
    {
        using namespace avis::scene::components;
        using scene::entity;

        constexpr const char* logger_name = "workbench";

        constexpr std::array<std::uint8_t, 4> filled_color{ 255, 0, 255, 255 };
        constexpr std::array<std::uint8_t, 4> changed_color{ 255, 140, 0, 255 };
        constexpr scene::color bounds_color{ .red = 0.55f, .green = 0.55f, .blue = 0.55f, .alpha = 1.0f };
        constexpr scene::color marker_color{ .red = 1.0f, .green = 0.0f, .blue = 1.0f, .alpha = 1.0f };

        // A tile id from the stream, checked when it was decoded
        geo::cell_id cell_of(const std::uint64_t value) noexcept
        {
            return geo::cell_id::from_value(value).value_or(geo::cell_id{});
        }

        int clamp_bias(const int bias) noexcept
        {
            return std::clamp(bias, -maximum_tile_lod_bias, maximum_tile_lod_bias);
        }
    } // namespace

    float
        tile_screen_size(const Eigen::Vector3f& centre, const float radius, const rendering::view_point& view) noexcept
    {
        const float distance = (centre - view.eye).norm();
        if (distance <= radius)
        {
            return std::numeric_limits<float>::infinity();
        }
        const float half_angle_tangent = std::tan(0.5f * view.vertical_field_of_view);
        const float projected = radius / std::sqrt(distance * distance - radius * radius); // tangent of the half angle
        return 2.0f * view.viewport_height * 0.5f * projected / half_angle_tangent;
    }

    bool split_tile(const float screen_pixels, const int bias) noexcept
    {
        return screen_pixels > std::ldexp(tile_split_pixels, -clamp_bias(bias));
    }

    std::array<std::uint8_t, 4>
        tile_face_color(const world_asset::class_id class_id, const std::uint8_t flags, const bool debug) noexcept
    {
        if (debug && (flags & world_asset::face_filled) != 0)
        {
            return filled_color;
        }
        if (debug && (flags & world_asset::face_changed) != 0)
        {
            return changed_color;
        }
        return lidar_label_color(class_id);
    }

    scene::mesh_data make_tile_mesh_data(const world_asset::tile_mesh& tile, const bool debug)
    {
        scene::mesh_data data;
        data.topology = scene::mesh_topology::triangles;
        data.attributes = scene::vertex_attribute::normal | scene::vertex_attribute::color0;
        const std::size_t faces = tile.face_count();
        data.positions.reserve(faces * 3);
        data.normals.reserve(faces * 3);
        data.color0.reserve(faces * 3);
        const bool has_normals = tile.normals.size() == tile.positions.size();
        for (std::size_t face = 0; face < faces; ++face)
        {
            const std::array<std::uint8_t, 4> color =
                face < tile.faces.size() ? tile_face_color(tile.faces.classes[face], tile.faces.flags[face], debug) :
                                           lidar_label_color(0);
            const Eigen::Vector3f& a = tile.positions[tile.indices[face * 3]];
            const Eigen::Vector3f& b = tile.positions[tile.indices[face * 3 + 1]];
            const Eigen::Vector3f& c = tile.positions[tile.indices[face * 3 + 2]];
            const Eigen::Vector3f flat = (b - a).cross(c - a).normalized();
            for (std::size_t corner = 0; corner < 3; ++corner)
            {
                const std::uint32_t index = tile.indices[face * 3 + corner];
                data.positions.push_back(tile.positions[index]);
                data.normals.push_back(scene::encode_octahedral(has_normals ? tile.normals[index] : flat));
                data.color0.push_back(color);
            }
        }
        data.primitives.push_back({ .vertex_count = static_cast<std::uint32_t>(data.positions.size()) });
        return data;
    }

    void recolor_tile_mesh(scene::mesh_data& data, const world_asset::face_attributes& faces, const bool debug)
    {
        const std::size_t count = std::min(faces.size(), data.color0.size() / 3);
        for (std::size_t face = 0; face < count; ++face)
        {
            const std::array<std::uint8_t, 4> color = tile_face_color(faces.classes[face], faces.flags[face], debug);
            for (std::size_t corner = 0; corner < 3; ++corner)
            {
                data.color0[face * 3 + corner] = color;
            }
        }
    }

    world_tile_representation::world_tile_representation(
        scene::asset_cache& assets,
        material_cache& materials,
        const shared_assets& shared,
        world_tiles::tile_cache* const cache) :
        assets_{ assets },
        materials_{ materials },
        shared_{ shared },
        cache_{ cache }
    {
        world_asset::add_face_attributes_handler(handlers_);
        if (cache_ != nullptr)
        {
            fetcher_ = std::make_unique<world_tiles::tile_fetcher>(*cache_);
        }
    }

    world_tile_representation::~world_tile_representation()
    {
        fetcher_.reset();
        loads_.request_stop();
        stdexec::sync_wait(loads_.on_empty());
        for (const auto& [hash, loaded] : meshes_)
        {
            assets_.release(loaded.mesh);
        }
        if (segment_.valid())
        {
            assets_.release(segment_);
        }
    }

    void world_tile_representation::set_fetch(world_tiles::tile_fetch fetch)
    {
        if (fetcher_)
        {
            fetcher_->set_fetch(std::move(fetch));
        }
    }

    void world_tile_representation::collect(
        const scene::scene& scene, std::vector<cell>& cells, std::vector<std::size_t>& roots) const
    {
        const entt::registry& registry = scene.registry();
        std::unordered_map<std::uint64_t, std::size_t> by_id;
        for (const auto [tile, component] : registry.view<world_tile>().each())
        {
            if (component.lods.empty())
            {
                continue;
            }
            const Eigen::Affine3f& world = scene.world(tile);
            const Eigen::Vector3f centre = 0.5f * (component.bounds.minimum + component.bounds.maximum);
            cells.push_back(
                { .tile = tile,
                  .id = component.tile_id,
                  .level = component.lods.front().lod,
                  .hash = component.lods.front().hash,
                  .centre = world * centre,
                  .radius = 0.5f * (component.bounds.maximum - component.bounds.minimum).norm() });
            by_id.emplace(component.tile_id, cells.size() - 1);
        }
        for (std::size_t at = 0; at < cells.size(); ++at)
        {
            const geo::cell_id id = cell_of(cells[at].id);
            const auto parent = id.level() > 0 ? by_id.find(id.parent().value()) : by_id.end();
            if (parent != by_id.end())
            {
                cells[parent->second].children.push_back(at);
            }
            else
            {
                roots.push_back(at);
            }
        }
    }

    std::vector<std::size_t> world_tile_representation::choose(
        const std::vector<cell>& cells, const std::vector<std::size_t>& roots, const presentation_state& state) const
    {
        const int bias = clamp_bias(state.world_tiles.lod_bias) + budget_bias_;
        std::vector<std::size_t> chosen;
        std::vector<std::size_t> visiting = roots;
        while (!visiting.empty())
        {
            const std::size_t at = visiting.back();
            visiting.pop_back();
            const cell& here = cells[at];
            if (!here.children.empty() && state.view &&
                split_tile(tile_screen_size(here.centre, here.radius, *state.view), bias))
            {
                visiting.insert(visiting.end(), here.children.begin(), here.children.end());
            }
            else
            {
                chosen.push_back(at);
            }
        }
        return chosen;
    }

    bool world_tile_representation::view_changed(const scene::scene& scene, const presentation_state& state) const
    {
        std::vector<cell> cells;
        std::vector<std::size_t> roots;
        collect(scene, cells, roots);
        const std::vector<std::size_t> chosen = choose(cells, roots, state);
        if (chosen.size() != chosen_.size())
        {
            return true;
        }
        return !std::ranges::all_of(chosen, [&](const std::size_t at) { return chosen_.contains(cells[at].id); });
    }

    void world_tile_representation::update(scene::scene& scene, const presentation_state& state)
    {
        // Tiles that went (a new world_tiles destroys the last ones, and their parts with them)
        const bool had_tiles = !tiles_.empty();
        std::erase_if(tiles_, [&](const auto& item) { return !scene.alive(item.first); });
        if (had_tiles && tiles_.empty())
        {
            budget_bias_ = 0; // another world: the budget starts over
        }

        // The debug colouring changed: the loaded meshes again
        if (state.world_tiles.debug_colouring != debug_)
        {
            debug_ = state.world_tiles.debug_colouring;
            for (auto& [hash, loaded] : meshes_)
            {
                const scene::versioned_mesh current = assets_.current(loaded.mesh);
                if (current.data == nullptr || loaded.faces == nullptr)
                {
                    continue;
                }
                scene::mesh_data data = *current.data;
                recolor_tile_mesh(data, *loaded.faces, debug_);
                if (result<void> updated = assets_.update_mesh(loaded.mesh, std::move(data)); !updated)
                {
                    log::get(logger_name)
                        ->warn("world tiles: {:016x} couldn't be recoloured: {}", hash, updated.error());
                }
                loaded.debug = debug_;
            }
        }

        take_loads(scene);
        if (fetcher_)
        {
            for (const std::uint64_t hash : fetcher_->poll())
            {
                static_cast<void>(hash); // the next pass finds it in the cache
            }
        }

        std::vector<cell> cells;
        std::vector<std::size_t> roots;
        collect(scene, cells, roots);
        const std::vector<std::size_t> chosen = choose(cells, roots, state);

        std::unordered_map<std::uint64_t, std::size_t> by_id;
        for (std::size_t at = 0; at < cells.size(); ++at)
        {
            by_id.emplace(cells[at].id, at);
            tiles_[cells[at].tile].chosen = false;
        }
        chosen_.clear();
        for (const std::size_t at : chosen)
        {
            chosen_.insert(cells[at].id);
            tiles_[cells[at].tile].chosen = true;
        }

        // Loads and fetches for the chosen cells without a mesh, in front of the view first, then nearest
        std::vector<std::pair<std::pair<bool, float>, std::size_t>> missing;
        for (const std::size_t at : chosen)
        {
            const cell& here = cells[at];
            if (meshes_.contains(here.hash) || loading_.contains(here.hash) || failed_.contains(here.hash))
            {
                continue;
            }
            bool behind = false;
            float distance = 0.0f;
            if (state.view)
            {
                const Eigen::Vector3f offset = here.centre - state.view->eye;
                distance = offset.norm();
                behind = offset.dot(state.view->forward) < -here.radius;
            }
            missing.push_back({ { behind, distance }, at });
        }
        std::ranges::sort(missing, {}, &std::pair<std::pair<bool, float>, std::size_t>::first);
        std::vector<world_tiles::tile_request> fetches;
        for (const auto& [order, at] : missing)
        {
            const cell& here = cells[at];
            if (cache_ != nullptr && cache_->contains(here.hash))
            {
                start_load(here.hash, here.id, here.level, debug_);
            }
            else
            {
                fetches.push_back({ .tile_id = here.id, .lod = here.level, .hash = here.hash });
            }
        }
        if (fetcher_)
        {
            fetcher_->want(std::move(fetches));
        }

        // What's drawn. A cell drawn now but no longer chosen stays while a chosen cell above or below it has no mesh
        // yet; the chosen cells it covers wait for it to go.
        const auto ready = [&](const cell& here) { return meshes_.contains(here.hash); };
        const auto related_chosen = [&](const std::size_t at, auto&& visit)
        {
            // The chosen cells above it
            geo::cell_id id = cell_of(cells[at].id);
            while (id.level() > 0)
            {
                id = id.parent();
                const auto found = by_id.find(id.value());
                if (found == by_id.end())
                {
                    break;
                }
                if (chosen_.contains(id.value()))
                {
                    visit(found->second);
                }
            }
            // and below it
            std::vector<std::size_t> below = cells[at].children;
            while (!below.empty())
            {
                const std::size_t next = below.back();
                below.pop_back();
                if (chosen_.contains(cells[next].id))
                {
                    visit(next);
                }
                else
                {
                    below.insert(below.end(), cells[next].children.begin(), cells[next].children.end());
                }
            }
        };
        std::unordered_set<std::size_t> kept;
        for (std::size_t at = 0; at < cells.size(); ++at)
        {
            const tile_state& here = tiles_[cells[at].tile];
            if (here.chosen || here.mesh_part == entt::null || !scene.alive(here.mesh_part))
            {
                continue;
            }
            bool waiting = false;
            related_chosen(at, [&](const std::size_t other) { waiting = waiting || !ready(cells[other]); });
            if (waiting && ready(cells[at]))
            {
                kept.insert(at);
            }
        }
        std::unordered_set<std::size_t> covered; // chosen cells a kept cell stands in for
        for (const std::size_t at : kept)
        {
            related_chosen(at, [&](const std::size_t other) { covered.insert(other); });
        }

        std::unordered_set<std::uint64_t> used;
        for (std::size_t at = 0; at < cells.size(); ++at)
        {
            const cell& here = cells[at];
            tile_state& tile = tiles_[here.tile];
            if (kept.contains(at))
            {
                used.insert(here.hash);
                hide(scene, tile.bounds_part);
                continue;
            }
            if (!tile.chosen)
            {
                hide(scene, tile.mesh_part);
                hide(scene, tile.bounds_part);
                continue;
            }
            used.insert(here.hash);
            if (covered.contains(at))
            {
                hide(scene, tile.mesh_part);
                hide(scene, tile.bounds_part);
            }
            else if (ready(here))
            {
                show_mesh(scene, here.tile, tile, here.hash);
                hide(scene, tile.bounds_part);
            }
            else
            {
                hide(scene, tile.mesh_part);
                show_bounds(scene, here.tile, tile);
            }
        }
        for (const std::uint64_t hash : loading_)
        {
            used.insert(hash);
        }
        release_unused(used);

        // Over the budget: a level coarser everywhere, at most three
        const std::uint64_t budget = std::uint64_t{ state.representation.world_tiles.budget_mib } << 20;
        if (statistics().bytes > budget && budget_bias_ > -maximum_tile_lod_bias)
        {
            --budget_bias_;
            log::get(logger_name)
                ->warn(
                    "world tiles: the tiles' budget ({} MiB) is full: drawing them {} level(s) coarser; raise "
                    "representation.world_tiles.budget_mib",
                    budget >> 20,
                    -budget_bias_);
        }

        update_markers(scene, debug_);
    }

    void world_tile_representation::take_loads(scene::scene& scene)
    {
        static_cast<void>(scene);
        std::vector<outcome> finished;
        {
            const std::scoped_lock lock{ mutex_ };
            finished.swap(finished_);
        }
        for (auto& [hash, prepared] : finished)
        {
            loading_.erase(hash);
            if (!prepared)
            {
                failed_.insert(hash);
                log::get(logger_name)
                    ->error(
                        "world tiles: {:016x} can't be loaded, so its bounds stay drawn: {}", hash, prepared.error());
                continue;
            }
            if (prepared->debug != debug_)
            {
                recolor_tile_mesh(prepared->data, *prepared->faces, debug_);
            }
            const std::uint64_t bytes = prepared->data.byte_size();
            result<scene::mesh_handle> created = assets_.create_mesh(std::move(prepared->data));
            if (!created)
            {
                failed_.insert(hash);
                log::get(logger_name)->error("world tiles: {:016x}: {}", hash, created.error());
                continue;
            }
            meshes_[hash] = { .mesh = *created, .faces = std::move(prepared->faces), .bytes = bytes, .debug = debug_ };
        }
    }

    void world_tile_representation::start_load(
        const std::uint64_t hash, const std::uint64_t tile_id, const std::uint8_t lod, const bool debug)
    {
        const std::optional<std::filesystem::path> path = cache_ != nullptr ? cache_->find(hash) : std::nullopt;
        if (!path)
        {
            return;
        }
        loading_.insert(hash);
        const world_asset::tile_entry entry{ .tile = cell_of(tile_id), .lod = lod, .gltf_hash = hash };
        loads_.spawn(
            assets_.load_gltf(*path, handlers_, hash) |
            stdexec::then(
                [this, hash, entry, debug](scene::gltf_asset_set set) noexcept
                {
                    result<world_asset::tile_mesh> tile = world_asset::detail::take_tile_mesh(assets_, set, entry);
                    if (!tile)
                    {
                        finish(hash, std::unexpected{ std::move(tile.error()) });
                        return;
                    }
                    try
                    {
                        prepared_mesh prepared{ .data = make_tile_mesh_data(*tile, debug),
                                                .faces = std::make_shared<const world_asset::face_attributes>(
                                                    std::move(tile->faces)),
                                                .debug = debug };
                        finish(hash, std::move(prepared));
                    }
                    catch (...)
                    {
                        finish(hash, std::unexpected{ make_error(std::current_exception()) });
                    }
                }) |
            stdexec::upon_error([this, hash](error failure) noexcept
                                { finish(hash, std::unexpected{ std::move(failure) }); }) |
            stdexec::upon_stopped(
                [this, hash]() noexcept
                { finish(hash, std::unexpected{ make_error(generic_error_kind::cancelled, "stopped") }); }));
    }

    void world_tile_representation::finish(const std::uint64_t hash, result<prepared_mesh> prepared) noexcept
    {
        try
        {
            const std::scoped_lock lock{ mutex_ };
            finished_.emplace_back(hash, std::move(prepared));
        }
        catch (...)
        {
            // Out of memory: the tile stays loading, drawn as its bounds
        }
    }

    void world_tile_representation::show_mesh(
        scene::scene& scene, const entity tile, tile_state& state, const std::uint64_t hash)
    {
        const loaded_mesh& loaded = meshes_.at(hash);
        const result<scene::material_handle> material =
            materials_.get({ .role = material_role::geometry, .lit = true, .vertex_colors = true });
        if (!material)
        {
            log::get(logger_name)->error("world tiles: no material: {}", material.error());
            return;
        }
        if (state.mesh_part == entt::null || !scene.alive(state.mesh_part))
        {
            const result<entity> part = scene.create_entity(
                { .name = std::format("{} · mesh", scene.registry().get<identity>(tile).name),
                  .category = scene::entity_category::helper,
                  .parent = tile,
                  .represents = tile });
            if (!part)
            {
                log::get(logger_name)->error("world tiles: {}", part.error());
                return;
            }
            state.mesh_part = *part;
        }
        apply_part(scene, state.mesh_part, { .name = "mesh", .mesh = loaded.mesh, .materials = { *material } });
    }

    void world_tile_representation::show_bounds(scene::scene& scene, const entity tile, tile_state& state)
    {
        const world_tile& component = scene.registry().get<world_tile>(tile);
        const result<scene::material_handle> material =
            materials_.get({ .role = material_role::lines, .base_color = bounds_color, .line_width = 1.0f });
        if (!material)
        {
            log::get(logger_name)->error("world tiles: no material: {}", material.error());
            return;
        }
        const Eigen::Vector3f extent =
            (component.bounds.maximum - component.bounds.minimum).cwiseMax(Eigen::Vector3f::Constant(0.01f));
        const scene::transform local{ .position = 0.5f * (component.bounds.minimum + component.bounds.maximum),
                                      .scale = extent };
        if (state.bounds_part == entt::null || !scene.alive(state.bounds_part))
        {
            const result<entity> part = scene.create_entity(
                { .name = std::format("{} · bounds", scene.registry().get<identity>(tile).name),
                  .category = scene::entity_category::helper,
                  .parent = tile,
                  .local = local,
                  .represents = tile });
            if (!part)
            {
                log::get(logger_name)->error("world tiles: {}", part.error());
                return;
            }
            state.bounds_part = *part;
        }
        apply_part(
            scene,
            state.bounds_part,
            { .name = "bounds",
              .mesh = shared_.cube_edges(),
              .materials = { *material },
              .flags = overlay_flags,
              .local = local });
    }

    void world_tile_representation::hide(scene::scene& scene, entity& part)
    {
        if (part != entt::null && scene.alive(part))
        {
            static_cast<void>(scene.destroy_entity(part));
        }
        part = entt::null;
    }

    void world_tile_representation::release_unused(const std::unordered_set<std::uint64_t>& used)
    {
        for (auto at = meshes_.begin(); at != meshes_.end();)
        {
            if (used.contains(at->first))
            {
                ++at;
                continue;
            }
            assets_.release(at->second.mesh); // the parts that drew it went first
            at = meshes_.erase(at);
        }
    }

    result<scene::mesh_handle> world_tile_representation::segment_mesh(scene::scene& scene)
    {
        if (segment_.valid())
        {
            return segment_;
        }
        scene::mesh_data data;
        data.topology = scene::mesh_topology::lines;
        data.positions = { Eigen::Vector3f::Zero(), -Eigen::Vector3f::UnitZ() };
        data.primitives.push_back({ .vertex_count = 2 });
        result<scene::mesh_handle> created = scene.assets().create_mesh(std::move(data));
        if (created)
        {
            segment_ = *created;
        }
        return created;
    }

    void world_tile_representation::update_markers(scene::scene& scene, const bool debug)
    {
        entt::registry& registry = scene.registry();
        std::unordered_set<entity> wanted;
        if (debug)
        {
            const result<scene::material_handle> material =
                materials_.get({ .role = material_role::lines, .base_color = marker_color, .line_width = 2.0f });
            const result<scene::mesh_handle> segment = material ? segment_mesh(scene) : result<scene::mesh_handle>{};
            // Collected first: making a marker adds to the views
            struct flagged
            {
                entity actor = entt::null;
                double metres = 0.0;
                float height = 0.0f;
            };
            std::vector<flagged> actors;
            for (const auto [actor, who, shape, values] : registry.view<identity, display_shape, properties>().each())
            {
                if (who.category != scene::entity_category::actor || !material || !segment)
                {
                    continue;
                }
                const property_entry* const offset = values.find("actor.height_offset");
                const double* const metres = offset != nullptr ? std::get_if<double>(&offset->value) : nullptr;
                if (metres != nullptr && std::abs(*metres) > height_offset_flag)
                {
                    actors.push_back({ .actor = actor, .metres = *metres, .height = shape.extent.z() });
                }
            }
            for (const auto [actor, metres, height] : actors)
            {
                wanted.insert(actor);
                // From the box's bottom (boxes are centred on the origin) down to the ground, or up to it when the box
                // is below it
                const float length = static_cast<float>(std::abs(metres));
                const float bottom = -0.5f * height;
                const scene::transform local{
                    .position = Eigen::Vector3f{ 0.0f, 0.0f, metres > 0.0 ? bottom : bottom + length },
                    .scale = Eigen::Vector3f{ 1.0f, 1.0f, length }
                };
                entity& marker = markers_.try_emplace(actor, entt::null).first->second; // entity{} is 0, not null
                if (marker == entt::null || !scene.alive(marker))
                {
                    const result<entity> part = scene.create_entity(
                        { .name = std::format("{} · height offset", registry.get<identity>(actor).name),
                          .category = scene::entity_category::helper,
                          .parent = actor,
                          .local = local,
                          .represents = actor });
                    if (!part)
                    {
                        markers_.erase(actor);
                        continue;
                    }
                    marker = *part;
                }
                apply_part(
                    scene,
                    marker,
                    { .name = "height offset",
                      .mesh = *segment,
                      .materials = { *material },
                      .layer = scene::draw_layer::overlay,
                      .flags = overlay_flags,
                      .local = local });
            }
        }
        for (auto at = markers_.begin(); at != markers_.end();)
        {
            if (wanted.contains(at->first))
            {
                ++at;
                continue;
            }
            hide(scene, at->second);
            at = markers_.erase(at);
        }
    }

    bool world_tile_representation::busy() const noexcept
    {
        return !loading_.empty() || (fetcher_ && (fetcher_->in_flight() != 0));
    }

    void world_tile_representation::clear() noexcept
    {
        tiles_.clear();
        chosen_.clear();
        markers_.clear();
        budget_bias_ = 0;
        // The meshes are this object's references: released here, since no part draws them any more
        for (const auto& [hash, loaded] : meshes_)
        {
            assets_.release(loaded.mesh);
        }
        meshes_.clear();
    }

    world_tile_statistics world_tile_representation::statistics() const noexcept
    {
        world_tile_statistics statistics{ .tiles = tiles_.size(),
                                          .loading = loading_.size(),
                                          .fetching = fetcher_ ? fetcher_->in_flight() + fetcher_->queued() : 0,
                                          .budget_bias = budget_bias_ };
        for (const auto& [tile, state] : tiles_)
        {
            statistics.drawn += state.mesh_part != entt::null ? 1 : 0;
        }
        for (const auto& [hash, loaded] : meshes_)
        {
            statistics.bytes += loaded.bytes;
        }
        return statistics;
    }

    bool world_tile_representation::chosen(const entity tile) const
    {
        const auto found = tiles_.find(tile);
        return found != tiles_.end() && found->second.chosen;
    }

    entity world_tile_representation::mesh_part(const entity tile) const
    {
        const auto found = tiles_.find(tile);
        return found != tiles_.end() ? found->second.mesh_part : entt::null;
    }

    entity world_tile_representation::bounds_part(const entity tile) const
    {
        const auto found = tiles_.find(tile);
        return found != tiles_.end() ? found->second.bounds_part : entt::null;
    }

    entity world_tile_representation::height_marker(const entity actor) const
    {
        const auto found = markers_.find(actor);
        return found != markers_.end() ? found->second : entt::null;
    }
} // namespace avis::workbench::representation
