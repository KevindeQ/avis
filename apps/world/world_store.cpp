#include "world/world_store.h"

#include "avis/log.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/threading/parallel_helpers.h"
#include "avis/world_asset/error.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <exception>
#include <filesystem>
#include <format>
#include <future>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace avis::world
{
    result<tile_handle> tile_source::read_now(const geo::cell_id tile)
    {
        auto done = std::make_shared<std::promise<result<tile_handle>>>();
        std::future<result<tile_handle>> finished = done->get_future();
        read(tile, [done](result<tile_handle> outcome) { done->set_value(std::move(outcome)); });
        return finished.get();
    }

    double active_radius(
        const std::span<const double> lidar_ranges_m,
        const std::span<const double> camera_max_distances_m,
        const std::optional<double> setup_active_radius_m)
    {
        double range = 0.0;
        for (const double lidar : lidar_ranges_m)
        {
            range = std::max(range, lidar);
        }
        for (const double camera : camera_max_distances_m)
        {
            range = std::max(range, std::min(camera, active_radius_camera_cap_m));
        }
        const double automatic = range + active_radius_margin_m;
        return setup_active_radius_m ? std::max(automatic, *setup_active_radius_m) : automatic;
    }

    namespace
    {
        std::string utf8(const std::filesystem::path& path)
        {
            const std::u8string text = path.generic_u8string();
            return { reinterpret_cast<const char*>(text.data()), text.size() };
        }

        // A full-detail tile's bounds in the run frame, in x and y: its anchor-frame box carried through its eight
        // corners, as tile_index::tiles_near computes them
        struct leaf_box
        {
            geo::cell_id tile;
            Eigen::Vector2d min;
            Eigen::Vector2d max;
        };

        leaf_box box_in_run(const world_asset::tile_entry& entry, const geo::rigid_transform& anchor_to_run)
        {
            leaf_box box{
                .tile = entry.tile,
                .min = Eigen::Vector2d::Constant(std::numeric_limits<double>::infinity()),
                .max = Eigen::Vector2d::Constant(-std::numeric_limits<double>::infinity()),
            };
            for (int corner = 0; corner < 8; ++corner)
            {
                const Eigen::Vector3d local{
                    static_cast<double>((corner & 1) != 0 ? entry.aabb_max.x() : entry.aabb_min.x()),
                    static_cast<double>((corner & 2) != 0 ? entry.aabb_max.y() : entry.aabb_min.y()),
                    static_cast<double>((corner & 4) != 0 ? entry.aabb_max.z() : entry.aabb_min.z()),
                };
                const Eigen::Vector3d run = anchor_to_run.apply(entry.origin + local);
                box.min = box.min.cwiseMin(run.head<2>());
                box.max = box.max.cwiseMax(run.head<2>());
            }
            return box;
        }

        bool meets(const leaf_box& box, const Eigen::Vector2d& centre, const double radius_m)
        {
            const Eigen::Vector2d nearest = centre.cwiseMax(box.min).cwiseMin(box.max);
            return (nearest - centre).squaredNorm() <= radius_m * radius_m;
        }

        // The world a load opened, shared with the loads in progress
        struct world_context
        {
            std::shared_ptr<const world_asset::world_asset_pack> pack;
            geo::run_frame frame;
            std::map<geo::cell_id, world_asset::tile_entry> leaves; // the full-detail entries
            std::vector<leaf_box> boxes; // sorted by tile
            Eigen::Vector2d min = Eigen::Vector2d::Zero(); // the union of the boxes
            Eigen::Vector2d max = Eigen::Vector2d::Zero();

            bool within(const double radius_m) const
            {
                return !boxes.empty() && (max - min).norm() <= radius_m;
            }
        };

        std::shared_ptr<const world_context>
            make_context(std::shared_ptr<const world_asset::world_asset_pack> pack, const geo::run_frame& frame)
        {
            auto context = std::make_shared<world_context>(world_context{ .pack = std::move(pack), .frame = frame });
            std::vector<std::pair<geo::cell_id, geo::rigid_transform>> transforms; // per anchor, few
            for (world_asset::tile_entry& entry : context->pack->index().tiles()) // sorted by (tile, lod)
            {
                if (entry.lod != geo::leaf_level)
                {
                    continue;
                }
                auto transform = std::ranges::find(transforms, entry.anchor, &decltype(transforms)::value_type::first);
                if (transform == transforms.end())
                {
                    transforms.emplace_back(entry.anchor, geo::anchor_to_run(entry.anchor, frame.anchor));
                    transform = std::prev(transforms.end());
                }
                context->boxes.push_back(box_in_run(entry, transform->second));
                context->leaves.emplace(entry.tile, std::move(entry));
            }
            if (!context->boxes.empty())
            {
                context->min = context->boxes.front().min;
                context->max = context->boxes.front().max;
                for (const leaf_box& box : context->boxes)
                {
                    context->min = context->min.cwiseMin(box.min);
                    context->max = context->max.cwiseMax(box.max);
                }
            }
            return context;
        }

        // The tile's same-level neighbours (edges and corners), columns wrapping at the antimeridian
        std::vector<geo::cell_id> neighbours_of(const geo::cell_id tile)
        {
            std::vector<geo::cell_id> neighbours;
            const std::uint8_t level = tile.level();
            const std::int64_t columns = std::int64_t{ 1 } << level;
            for (int dy = -1; dy <= 1; ++dy)
            {
                for (int dx = -1; dx <= 1; ++dx)
                {
                    const std::int64_t y = std::int64_t{ tile.y() } + dy;
                    if ((dx == 0 && dy == 0) || y < 0 || y >= columns)
                    {
                        continue;
                    }
                    const std::int64_t x = (std::int64_t{ tile.x() } + dx + columns) % columns;
                    if (x == std::int64_t{ tile.x() } && y == std::int64_t{ tile.y() })
                    {
                        continue; // a level this coarse wraps onto itself
                    }
                    result<geo::cell_id> cell =
                        geo::cell_id::from_xyz(level, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(y));
                    if (cell)
                    {
                        neighbours.push_back(*cell);
                    }
                }
            }
            std::ranges::sort(neighbours);
            neighbours.erase(std::ranges::unique(neighbours).begin(), neighbours.end());
            return neighbours;
        }

        // A tile's border vertices as loaded, before any weld: the positions of its border vertices only, in vertex
        // order (so weld_borders' tie-break by vertex index is the same as on the whole tile)
        world_asset::run_tile borders_of(const world_asset::run_tile& tile)
        {
            world_asset::run_tile borders{
                .tile = tile.tile,
                .lod = tile.lod,
                .cell_version = tile.cell_version,
                .anchor = tile.anchor,
                .gltf_hash = tile.gltf_hash,
            };
            borders.positions.reserve(tile.borders.size());
            borders.borders.reserve(tile.borders.size());
            for (const world_asset::border_vertex& border : tile.borders)
            {
                borders.borders.push_back({ static_cast<std::uint32_t>(borders.positions.size()), border.edges });
                borders.positions.push_back(tile.positions[border.vertex]);
            }
            return borders;
        }

        std::uint64_t bytes_of(const world_asset::run_tile& tile)
        {
            const world_asset::face_attributes& faces = tile.faces;
            return sizeof(resident_tile) + tile.positions.size() * sizeof(Eigen::Vector3f) +
                   tile.normals.size() * sizeof(Eigen::Vector3f) + tile.indices.size() * sizeof(std::uint32_t) +
                   faces.classes.size() * sizeof(world_asset::class_id) + faces.materials.size() +
                   faces.reflectivity.size() + faces.flags.size() +
                   tile.borders.size() * sizeof(world_asset::border_vertex);
        }

        avis::error cancelled_error()
        {
            return make_error(generic_error_kind::cancelled, "the world store stopped, or its world was closed");
        }

        using callback = std::move_only_function<void()>;
    } // namespace

    struct world_store::impl
    {
        enum class slot_state : std::uint8_t
        {
            loading,
            resident
        };

        struct slot
        {
            slot_state state = slot_state::loading;
            tile_handle tile;
            std::uint64_t last_used = 0;
            bool active = false;
            bool urgent = false; // queued for an active set or a read, not only for prefetch
            bool started = false;
            std::vector<read_completion> readers;
        };

        struct job
        {
            geo::cell_id tile;
            std::uint64_t generation = 0;
            std::shared_ptr<const world_context> world;
        };

        struct pending_ensure
        {
            std::vector<geo::cell_id> tiles; // the active set, sorted
            std::size_t missing = 0;
            ensure_completion done;
            std::chrono::steady_clock::time_point started;
            std::vector<active_centre> centres; // for the prefetch once it completes
        };

        impl(io::io_context& io, const world_store_options& options) : cache{ io }, options{ options } {}

        // --- Loading (loader threads, no lock held) ---

        result<world_asset::run_tile> load_run_tile(const world_context& world, const world_asset::tile_entry& entry)
        {
            result<world_asset::tile_mesh> mesh =
                threading::sync_wait_result(world_asset::load_tile(cache, *world.pack, entry));
            if (!mesh)
            {
                return std::unexpected{ std::move(mesh).error() };
            }
            return world_asset::to_run_frame(*mesh, world.frame);
        }

        // The neighbour's borders as loaded: from the border cache, else loaded for them
        result<world_asset::run_tile> neighbour_borders(const job& work, const world_asset::tile_entry& entry)
        {
            {
                const std::scoped_lock lock{ mutex };
                if (work.generation == generation)
                {
                    if (const auto known = borders.find(entry.tile); known != borders.end())
                    {
                        return known->second;
                    }
                }
            }
            result<world_asset::run_tile> tile = load_run_tile(*work.world, entry);
            if (!tile)
            {
                return std::unexpected{ std::move(tile).error() };
            }
            world_asset::run_tile tile_borders = borders_of(*tile);
            const std::scoped_lock lock{ mutex };
            if (work.generation == generation)
            {
                borders.try_emplace(entry.tile, tile_borders);
                ++counters.border_loads;
            }
            return tile_borders;
        }

        result<tile_handle> load(const job& work)
        {
            const world_context& world = *work.world;
            const world_asset::tile_entry& entry = world.leaves.at(work.tile);
            result<world_asset::run_tile> tile = load_run_tile(world, entry);
            if (!tile)
            {
                return std::unexpected{ std::move(tile).error() };
            }
            world_asset::run_tile own_borders = borders_of(*tile);

            // Welded against every neighbour the world has, so the result doesn't depend on residency
            std::vector<world_asset::run_tile> group;
            group.push_back(std::move(*tile));
            for (const geo::cell_id neighbour : neighbours_of(work.tile))
            {
                const auto neighbour_entry = world.leaves.find(neighbour);
                if (neighbour_entry == world.leaves.end())
                {
                    continue;
                }
                result<world_asset::run_tile> neighbour_tile = neighbour_borders(work, neighbour_entry->second);
                if (!neighbour_tile)
                {
                    avis::error failure = std::move(neighbour_tile).error();
                    failure.message = std::format(
                        "tile {} can't be welded: its neighbour {} didn't load: {}",
                        work.tile.to_string(),
                        neighbour.to_string(),
                        failure.message);
                    return std::unexpected{ std::move(failure) };
                }
                group.push_back(std::move(*neighbour_tile));
            }
            const world_asset::weld_report report = world_asset::weld_borders(group);
            const std::size_t cracks = static_cast<std::size_t>(std::ranges::count_if(
                report.warnings, [&](const world_asset::weld_warning& warning) { return warning.tile == work.tile; }));
            if (cracks > 0)
            {
                log::get("world")->warn(
                    "tile {}: {} border vertices have no copy in their neighbour within {} m",
                    work.tile.to_string(),
                    cracks,
                    world_asset::border_tolerance_m);
            }

            {
                const std::scoped_lock lock{ mutex };
                if (work.generation == generation)
                {
                    borders.try_emplace(work.tile, std::move(own_borders));
                }
            }
            auto resident = std::make_shared<resident_tile>();
            resident->mesh = std::move(group.front());
            resident->bvh = geometry::mesh_bvh::build(resident->mesh);
            resident->bytes = bytes_of(resident->mesh) + resident->bvh.memory_bytes();
            return tile_handle{ std::move(resident) };
        }

        void loop(const std::stop_token& stop)
        {
            std::unique_lock lock{ mutex };
            while (true)
            {
                wake.wait(
                    lock, [&] { return stopping || stop.stop_requested() || !urgent.empty() || !prefetch.empty(); });
                if (stopping || stop.stop_requested())
                {
                    return;
                }
                std::deque<job>& queue = urgent.empty() ? prefetch : urgent;
                job work = std::move(queue.front());
                queue.pop_front();
                const auto found = slots.find(work.tile);
                if (work.generation != generation || found == slots.end() || found->second.started)
                {
                    idle.notify_all();
                    continue; // its world was closed, or it was queued twice (prefetch, then urgent)
                }
                found->second.started = true;
                ++running;
                lock.unlock();

                result<tile_handle> outcome = [&]() -> result<tile_handle>
                {
                    try
                    {
                        return load(work);
                    }
                    catch (...)
                    {
                        return std::unexpected{ make_error(std::current_exception()) };
                    }
                }();

                lock.lock();
                std::vector<callback> callbacks = finish(work, std::move(outcome));
                --running;
                lock.unlock();
                for (callback& call : callbacks)
                {
                    call();
                }
                lock.lock();
                idle.notify_all();
            }
        }

        // --- Under the lock ---

        std::vector<callback> finish(const job& work, result<tile_handle> outcome)
        {
            std::vector<callback> callbacks;
            if (work.generation != generation)
            {
                return callbacks; // its world was closed; the slot is gone
            }
            const auto found = slots.find(work.tile);
            if (found == slots.end())
            {
                return callbacks;
            }
            slot& entry = found->second;
            if (!outcome)
            {
                ++counters.load_failures;
                log::get("world")->error("tile {} didn't load: {}", work.tile.to_string(), outcome.error().message);
                for (read_completion& reader : entry.readers)
                {
                    callbacks.emplace_back([reader = std::move(reader), failure = outcome.error()]() mutable
                                           { reader(std::unexpected{ std::move(failure) }); });
                }
                slots.erase(found);
                if (pending && std::ranges::binary_search(pending->tiles, work.tile))
                {
                    callbacks.emplace_back([done = std::move(pending->done), failure = outcome.error()]() mutable
                                           { done(std::unexpected{ std::move(failure) }); });
                    pending.reset();
                }
                return callbacks;
            }

            entry.state = slot_state::resident;
            entry.tile = std::move(*outcome);
            entry.last_used = ++tick;
            resident_bytes += entry.tile->bytes;
            ++counters.loads;
            for (read_completion& reader : entry.readers)
            {
                callbacks.emplace_back([reader = std::move(reader), tile = entry.tile]() mutable { reader(tile); });
            }
            entry.readers.clear();

            if (pending && std::ranges::binary_search(pending->tiles, work.tile) && --pending->missing == 0)
            {
                callbacks.emplace_back(complete_pending());
            }
            evict();
            return callbacks;
        }

        // Publishes the pending active set and starts its prefetch; returns the completion to call
        callback complete_pending()
        {
            pending_ensure done = std::move(*pending);
            pending.reset();
            counters.wait_time += std::chrono::steady_clock::now() - done.started;
            publish(done.tiles);
            start_prefetch(done.centres);
            return [completion = std::move(done.done)]() mutable { completion(result<void>{}); };
        }

        void publish(const std::vector<geo::cell_id>& tiles)
        {
            auto set = std::make_shared<active_set>();
            set->radius_m = radius;
            set->whole_world = world && world->within(radius);
            set->tiles.reserve(tiles.size());
            for (const geo::cell_id tile : tiles)
            {
                set->tiles.push_back(slots.at(tile).tile);
            }
            active_tiles = std::move(set);
        }

        // Every full-detail tile within R of a centre, sorted by tile
        std::vector<geo::cell_id> select(const std::span<const active_centre> centres, const double radius_m) const
        {
            std::vector<geo::cell_id> tiles;
            if (!world)
            {
                return tiles;
            }
            for (const leaf_box& box : world->boxes)
            {
                const bool in_reach = std::ranges::any_of(
                    centres,
                    [&](const active_centre& centre) { return meets(box, centre.position.head<2>(), radius_m); });
                if (in_reach)
                {
                    tiles.push_back(box.tile);
                }
            }
            return tiles;
        }

        // Creates the slot and queues its load; urgent ones go before prefetch
        void queue_load(const geo::cell_id tile, const bool is_urgent)
        {
            auto [found, created] = slots.try_emplace(tile);
            slot& entry = found->second;
            if (!created && (entry.started || entry.state == slot_state::resident || (entry.urgent || !is_urgent)))
            {
                return;
            }
            entry.urgent = entry.urgent || is_urgent;
            (is_urgent ? urgent : prefetch).push_back(job{ tile, generation, world });
            wake.notify_one();
        }

        void start_prefetch(const std::span<const active_centre> centres)
        {
            if (!world || radius <= 0.0 || world->within(radius))
            {
                return;
            }
            const double horizon_s = std::chrono::duration<double>(options.prefetch_horizon).count();
            std::vector<active_centre> ahead;
            for (const active_centre& centre : centres)
            {
                const double distance = centre.velocity.head<2>().norm() * horizon_s;
                if (distance < 1e-3)
                {
                    continue;
                }
                const int samples = std::clamp(static_cast<int>(std::ceil(distance / (radius / 2.0))), 1, 16);
                for (int sample = 1; sample <= samples; ++sample)
                {
                    const double t = horizon_s * sample / samples;
                    ahead.push_back({ .position = centre.position + centre.velocity * t });
                }
            }
            for (const geo::cell_id tile : select(ahead, radius))
            {
                if (resident_bytes >= options.memory_budget)
                {
                    break; // prefetch never pushes the store over its budget
                }
                if (!slots.contains(tile))
                {
                    queue_load(tile, false);
                }
            }
        }

        // Least recently used first, over the resident tiles outside the active set
        void evict()
        {
            while (resident_bytes > options.memory_budget)
            {
                auto oldest = slots.end();
                for (auto at = slots.begin(); at != slots.end(); ++at)
                {
                    const slot& candidate = at->second;
                    if (candidate.state == slot_state::resident && !candidate.active &&
                        (oldest == slots.end() || candidate.last_used < oldest->second.last_used))
                    {
                        oldest = at;
                    }
                }
                if (oldest == slots.end())
                {
                    if (!budget_warned)
                    {
                        budget_warned = true;
                        log::get("world")->warn(
                            "the active tiles alone hold {} bytes, over world_store.memory_budget ({} bytes)",
                            resident_bytes,
                            options.memory_budget);
                    }
                    return;
                }
                resident_bytes -= oldest->second.tile->bytes;
                ++counters.evictions;
                slots.erase(oldest);
            }
        }

        // Drops every tile and queued load; returns the completions of the reads and ensure_active waiting for them
        std::vector<callback> drop_world()
        {
            std::vector<callback> callbacks;
            ++generation;
            for (auto& [tile, entry] : slots)
            {
                for (read_completion& reader : entry.readers)
                {
                    callbacks.emplace_back([reader = std::move(reader)]() mutable
                                           { reader(std::unexpected{ cancelled_error() }); });
                }
            }
            if (pending)
            {
                callbacks.emplace_back([done = std::move(pending->done)]() mutable
                                       { done(std::unexpected{ cancelled_error() }); });
                pending.reset();
            }
            slots.clear();
            borders.clear();
            urgent.clear();
            prefetch.clear();
            resident_bytes = 0;
            budget_warned = false;
            active_tiles = std::make_shared<active_set>();
            world.reset();
            idle.notify_all();
            return callbacks;
        }

        scene::asset_cache cache;
        world_store_options options;

        mutable std::mutex mutex;
        std::condition_variable_any wake;
        mutable std::condition_variable_any idle;
        bool stopping = false;
        std::vector<threading::thread_handle> threads;

        std::shared_ptr<const world_context> world;
        std::uint64_t generation = 0;
        std::map<geo::cell_id, slot> slots;
        std::map<geo::cell_id, world_asset::run_tile> borders; // every tile's borders as loaded, this world
        std::deque<job> urgent;
        std::deque<job> prefetch;
        std::size_t running = 0;
        std::uint64_t resident_bytes = 0;
        std::uint64_t tick = 0;
        double radius = active_radius_margin_m;
        std::shared_ptr<const active_set> active_tiles = std::make_shared<active_set>();
        std::optional<pending_ensure> pending;
        std::vector<geo::cell_id> active_ids; // the last ensure_active's, sorted
        bool budget_warned = false;
        world_store_telemetry counters;
    };

    result<std::unique_ptr<world_store>>
        world_store::create(io::io_context& io, threading::thread_pool& pool, const world_store_options options)
    {
        std::unique_ptr<world_store> store{ new world_store{ std::make_unique<impl>(io, options) } };
        impl* const state = store->impl_.get();
        const std::size_t count = std::max<std::size_t>(options.loader_threads, 1);
        for (std::size_t index = 0; index < count; ++index)
        {
            auto thread = pool.start(
                std::format("world store loader {}", index),
                [state](const std::stop_token stop) { state->loop(stop); });
            if (!thread)
            {
                return std::unexpected{ std::move(thread).error() }; // the destructor stops the threads started
            }
            state->threads.push_back(std::move(*thread));
        }
        return store;
    }

    world_store::world_store(std::unique_ptr<impl> state) noexcept : impl_{ std::move(state) } {}

    world_store::~world_store()
    {
        {
            const std::scoped_lock lock{ impl_->mutex };
            impl_->stopping = true;
        }
        impl_->wake.notify_all();
        for (threading::thread_handle& thread : impl_->threads)
        {
            thread.request_stop();
            thread.join();
        }
        std::vector<callback> callbacks;
        {
            const std::scoped_lock lock{ impl_->mutex };
            callbacks = impl_->drop_world();
        }
        for (callback& call : callbacks)
        {
            call();
        }
    }

    std::shared_ptr<const active_set> world_store::active() const
    {
        const std::scoped_lock lock{ impl_->mutex };
        return impl_->active_tiles;
    }

    std::vector<geo::cell_id> world_store::tiles_near(const Eigen::Vector3d& point_in_run, const double radius_m) const
    {
        const std::scoped_lock lock{ impl_->mutex };
        const active_centre centre{ .position = point_in_run };
        return impl_->select(std::span{ &centre, 1 }, radius_m);
    }

    void world_store::read(const geo::cell_id tile, read_completion done)
    {
        std::unique_lock lock{ impl_->mutex };
        if (!impl_->world || !impl_->world->leaves.contains(tile))
        {
            lock.unlock();
            done(
                std::unexpected{ world_asset::make_error(
                    world_asset::world_asset_error_kind::tile_missing,
                    std::format("the world has no tile {} at full detail", tile.to_string())) });
            return;
        }
        if (const auto found = impl_->slots.find(tile);
            found != impl_->slots.end() && found->second.state == impl::slot_state::resident)
        {
            found->second.last_used = ++impl_->tick;
            tile_handle handle = found->second.tile;
            lock.unlock();
            done(std::move(handle));
            return;
        }
        impl_->queue_load(tile, true);
        impl_->slots.at(tile).readers.push_back(std::move(done));
    }

    void world_store::open(std::shared_ptr<const world_asset::world_asset_pack> pack, const geo::run_frame& frame)
    {
        std::vector<callback> callbacks;
        {
            const std::scoped_lock lock{ impl_->mutex };
            const impl& state = *impl_;
            const bool same_world = state.world && state.world->frame == frame &&
                                    state.world->pack->directory() == pack->directory() &&
                                    state.world->pack->manifest().manifest_hash == pack->manifest().manifest_hash;
            if (same_world)
            {
                // A restart: the tiles stay, the active set starts empty
                for (const geo::cell_id tile : impl_->active_ids)
                {
                    if (const auto found = impl_->slots.find(tile); found != impl_->slots.end())
                    {
                        found->second.active = false;
                    }
                }
                impl_->active_ids.clear();
                impl_->active_tiles = std::make_shared<active_set>();
                log::get("world")->info(
                    "world '{}' reopened: {} tiles stay resident", pack->manifest().world_id, impl_->slots.size());
            }
            else
            {
                callbacks = impl_->drop_world();
                impl_->active_ids.clear();
                impl_->world = make_context(std::move(pack), frame);
                log::get("world")->info(
                    "world '{}' opened from {}: {} tiles at full detail",
                    impl_->world->pack->manifest().world_id,
                    utf8(impl_->world->pack->directory()),
                    impl_->world->leaves.size());
            }
        }
        for (callback& call : callbacks)
        {
            call();
        }
    }

    void world_store::set_active_radius(const double radius_m)
    {
        const std::scoped_lock lock{ impl_->mutex };
        impl_->radius = radius_m;
    }

    void world_store::ensure_active(const std::span<const active_centre> centres, ensure_completion done)
    {
        std::unique_lock lock{ impl_->mutex };
        impl& state = *impl_;
        if (!state.world)
        {
            lock.unlock();
            done(std::unexpected{ make_error(generic_error_kind::logic_error, "ensure_active: no world is open") });
            return;
        }
        if (state.pending)
        {
            lock.unlock();
            done(
                std::unexpected{
                    make_error(generic_error_kind::logic_error, "ensure_active: the previous one hasn't completed") });
            return;
        }

        std::vector<geo::cell_id> tiles;
        if (state.world->within(state.radius))
        {
            for (const leaf_box& box : state.world->boxes)
            {
                tiles.push_back(box.tile);
            }
        }
        else
        {
            tiles = state.select(centres, state.radius);
        }

        // The new set replaces the last: tiles that left it may be evicted
        for (const geo::cell_id tile : state.active_ids)
        {
            if (const auto found = state.slots.find(tile); found != state.slots.end())
            {
                found->second.active = false;
            }
        }
        std::size_t missing = 0;
        for (const geo::cell_id tile : tiles)
        {
            const bool was_active = std::ranges::binary_search(state.active_ids, tile);
            const auto found = state.slots.find(tile);
            if (found != state.slots.end() && found->second.state == impl::slot_state::resident)
            {
                found->second.last_used = ++state.tick;
                if (!was_active)
                {
                    ++state.counters.prefetch_hits;
                }
            }
            else
            {
                state.queue_load(tile, true);
                ++missing;
                ++state.counters.prefetch_misses;
            }
            state.slots.at(tile).active = true;
        }
        state.active_ids = tiles;

        if (missing == 0)
        {
            state.publish(tiles);
            state.start_prefetch(centres);
            state.evict();
            lock.unlock();
            done(result<void>{});
            return;
        }
        ++state.counters.waits;
        state.pending = impl::pending_ensure{
            .tiles = std::move(tiles),
            .missing = missing,
            .done = std::move(done),
            .started = std::chrono::steady_clock::now(),
            .centres = { centres.begin(), centres.end() },
        };
        state.evict();
    }

    void world_store::close()
    {
        std::vector<callback> callbacks;
        {
            const std::scoped_lock lock{ impl_->mutex };
            callbacks = impl_->drop_world();
            impl_->active_ids.clear();
        }
        for (callback& call : callbacks)
        {
            call();
        }
    }

    world_store_telemetry world_store::telemetry() const
    {
        const std::scoped_lock lock{ impl_->mutex };
        world_store_telemetry snapshot = impl_->counters;
        snapshot.resident_tiles = static_cast<std::size_t>(std::ranges::count_if(
            impl_->slots, [](const auto& entry) { return entry.second.state == impl::slot_state::resident; }));
        snapshot.resident_bytes = impl_->resident_bytes;
        snapshot.active_tiles = impl_->active_tiles->tiles.size();
        return snapshot;
    }

    bool world_store::resident(const geo::cell_id tile) const
    {
        const std::scoped_lock lock{ impl_->mutex };
        const auto found = impl_->slots.find(tile);
        return found != impl_->slots.end() && found->second.state == impl::slot_state::resident;
    }

    void world_store::wait_idle() const
    {
        std::unique_lock lock{ impl_->mutex };
        impl_->idle.wait(lock, [&] { return impl_->urgent.empty() && impl_->prefetch.empty() && impl_->running == 0; });
    }
} // namespace avis::world
