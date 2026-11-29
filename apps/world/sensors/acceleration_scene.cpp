#include "world/sensors/acceleration_scene.h"

#include "world/contacts.h"

#include "avis/rhi/barriers.h"
#include "avis/threading/parallel_helpers.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>

namespace avis::world::sensors
{
    namespace
    {
        namespace protocol = network::protocol;

        constexpr std::uint32_t own_attributes = 0xFFFF'FFFF; // instance_record::attributes: the faces'

        // As the shaders read it (raycast_mesh.hlsl)
        struct instance_record
        {
            std::uint32_t faces = 0; // SRV
            std::uint32_t attributes = own_attributes;
            std::uint32_t host = no_host;
            std::uint32_t group = visibility_group::every_index;
        };
        static_assert(sizeof(instance_record) == 16);

        constexpr std::uint64_t maximum_batch_bytes = std::uint64_t{ 64 } << 20; // of geometry per build submission

        // A hosted vehicle has no class of its own
        constexpr std::string_view vehicle_class_name = "car";

        std::uint64_t aligned(const std::uint64_t offset, const std::uint64_t alignment) noexcept
        {
            return (offset + alignment - 1) / alignment * alignment;
        }

        void barrier(sensor_recorder& commands, const rhi::access_state& before, const rhi::access_state& after)
        {
            const rhi::global_barrier entry{ .before = before, .after = after };
            commands.barrier(std::span{ &entry, 1 }, {}, {});
        }

        geo::rigid_transform to_transform(const protocol::pose& pose)
        {
            return { .translation = pose.position, .rotation = pose.orientation.cast<double>().normalized() };
        }

        std::array<float, 12> to_rows(const geo::rigid_transform& transform)
        {
            const Eigen::Matrix3f rotation = transform.rotation.normalized().toRotationMatrix().cast<float>();
            const Eigen::Vector3f translation = transform.translation.cast<float>();
            std::array<float, 12> rows{};
            for (int row = 0; row < 3; ++row)
            {
                for (int column = 0; column < 3; ++column)
                {
                    rows[static_cast<std::size_t>(row) * 4 + static_cast<std::size_t>(column)] = rotation(row, column);
                }
                rows[static_cast<std::size_t>(row) * 4 + 3] = translation(row);
            }
            return rows;
        }

        result<void> submit_and_wait(acceleration_views& views, rhi::compute_command_list list)
        {
            auto point = views.queue.submit(std::span{ &list, 1 });
            if (!point)
            {
                return std::unexpected{ std::move(point).error() };
            }
            return threading::sync_wait_result(views.synchronization.when_complete(*point));
        }

        std::uint64_t geometry_bytes(const shape_geometry& geometry) noexcept
        {
            return geometry.positions.size() * sizeof(Eigen::Vector3f) +
                   geometry.indices.size() * sizeof(std::uint32_t) + geometry.faces.size() * sizeof(face_record);
        }

        // A shape being built
        struct building
        {
            gpu_structure structure; // before its compaction
            gpu_buffer upload; // the faces, positions and indices, in that order
            gpu_buffer faces;
            rhi::triangle_geometry triangles;
            std::uint64_t faces_size = 0;
            std::uint64_t scratch_size = 0;
            std::uint64_t scratch_offset = 0;
            const shape_geometry* geometry = nullptr;

            rhi::bottom_level_description description() const
            {
                return { .geometries = std::span{ &triangles, 1 },
                         .flags = rhi::build_flags::prefer_fast_trace | rhi::build_flags::allow_compaction };
            }
        };

        result<building> prepare(acceleration_views& views, const shape_geometry& geometry)
        {
            building shape;
            shape.geometry = &geometry;
            shape.faces_size = geometry.faces.size() * sizeof(face_record);
            const std::uint64_t positions_offset = aligned(shape.faces_size, 16);
            const std::uint64_t positions_size = geometry.positions.size() * sizeof(Eigen::Vector3f);
            const std::uint64_t indices_offset = aligned(positions_offset + positions_size, 16);
            const std::uint64_t indices_size = geometry.indices.size() * sizeof(std::uint32_t);

            auto upload = gpu_buffer::create(
                views.memory,
                { .size = indices_offset + indices_size,
                  .usage = rhi::buffer_usage::shader_resource | rhi::buffer_usage::copy_source,
                  .memory = rhi::memory_type::upload,
                  .debug_name = "shape upload" });
            if (!upload)
            {
                return std::unexpected{ std::move(upload).error() };
            }
            shape.upload = std::move(*upload);
            std::byte* const bytes = shape.upload.bytes().data();
            std::memcpy(bytes, geometry.faces.data(), shape.faces_size);
            std::memcpy(bytes + positions_offset, geometry.positions.data(), positions_size);
            std::memcpy(bytes + indices_offset, geometry.indices.data(), indices_size);

            auto faces = gpu_buffer::create(
                views.memory,
                { .size = shape.faces_size,
                  .usage = rhi::buffer_usage::shader_resource | rhi::buffer_usage::copy_destination,
                  .debug_name = "shape faces" });
            if (!faces)
            {
                return std::unexpected{ std::move(faces).error() };
            }
            shape.faces = std::move(*faces);

            const rhi::gpu_address base = shape.upload.address();
            shape.triangles = { .vertices = { base.value + positions_offset },
                                .vertex_count = static_cast<std::uint32_t>(geometry.positions.size()),
                                .vertex_stride = sizeof(Eigen::Vector3f),
                                .indices = { base.value + indices_offset },
                                .index_count = static_cast<std::uint32_t>(geometry.indices.size()),
                                .opaque = geometry.opaque };
            const rhi::build_sizes sizes = views.tracing.sizes(shape.description());
            shape.scratch_size = sizes.scratch;
            auto structure = gpu_structure::create(views.tracing, sizes.result, geometry.name);
            if (!structure)
            {
                return std::unexpected{ std::move(structure).error() };
            }
            shape.structure = std::move(*structure);
            return shape;
        }

        // One batch: the builds in one submission, waited for since the compacted sizes are read on the CPU, then the
        // compactions in another
        result<std::vector<shape_handle>> build_batch(acceleration_views& views, const std::span<building> batch)
        {
            std::uint64_t scratch_size = 0;
            for (building& shape : batch)
            {
                shape.scratch_offset = scratch_size;
                scratch_size += shape.scratch_size; // a multiple of the alignment
            }
            auto scratch = gpu_buffer::create(
                views.memory,
                { .size = scratch_size,
                  .usage = rhi::buffer_usage::unordered_access,
                  .debug_name = "shape build scratch" });
            if (!scratch)
            {
                return std::unexpected{ std::move(scratch).error() };
            }
            auto builds = views.lists.acquire<rhi::queue_type::compute>("shape builds");
            if (!builds)
            {
                return std::unexpected{ std::move(builds).error() };
            }
            for (const building& shape : batch)
            {
                builds->copy_buffer(shape.faces.handle(), 0, shape.upload.handle(), 0, shape.faces_size);
                builds->build(
                    shape.structure.handle(), shape.description(), { scratch->address().value + shape.scratch_offset });
            }
            barrier(
                *builds,
                rhi::access_states::acceleration_structure_build,
                rhi::access_states::acceleration_structure_postbuild_source);
            for (const building& shape : batch)
            {
                builds->write_compacted_size(shape.structure.handle());
            }
            if (auto built = submit_and_wait(views, std::move(*builds)); !built)
            {
                return std::unexpected{ std::move(built).error() };
            }

            auto compactions = views.lists.acquire<rhi::queue_type::compute>("shape compactions");
            if (!compactions)
            {
                return std::unexpected{ std::move(compactions).error() };
            }
            std::vector<shape_handle> shapes;
            for (building& shape : batch)
            {
                auto compacted = gpu_structure::create(
                    views.tracing,
                    aligned(
                        views.tracing.compacted_size(shape.structure.handle()), rhi::acceleration_structure_alignment),
                    shape.geometry->name);
                if (!compacted)
                {
                    return std::unexpected{ std::move(compacted).error() };
                }
                compactions->compact(compacted->handle(), shape.structure.handle());
                auto finished = std::make_shared<sensors::shape>();
                finished->structure = std::move(*compacted);
                finished->faces = std::move(shape.faces);
                finished->face_count = static_cast<std::uint32_t>(shape.geometry->faces.size());
                shapes.push_back(std::move(finished));
            }
            // Later submissions read them
            barrier(
                *compactions,
                rhi::access_states::acceleration_structure_copy_destination,
                rhi::access_states::acceleration_structure_build_input);
            auto submitted = views.queue.submit(std::span{ &*compactions, 1 });
            if (!submitted)
            {
                return std::unexpected{ std::move(submitted).error() };
            }
            return shapes;
        }
    } // namespace

    ray_visibility
        visible_from(const composed_state& state, const std::size_t host_index, const bool skip_own_vehicle) noexcept
    {
        const visibility_group group =
            host_index < state.vehicles.size() ? state.vehicles[host_index].group : visibility_group::every();
        ray_visibility visible{
            .reject_candidates = vehicles_share_bits(state.vehicles.size()),
            .own_host = skip_own_vehicle ? static_cast<std::uint32_t>(host_index) : no_host,
            .group = group.index,
        };
        for (std::size_t i = 0; i < state.vehicles.size(); ++i)
        {
            if (sees(group, state.vehicles[i].group) && !(skip_own_vehicle && i == host_index))
            {
                visible.mask = static_cast<std::uint8_t>(visible.mask | vehicle_mask(i));
            }
        }
        return visible;
    }

    acceleration_views::acceleration_views(rhi::render_hardware_interface& hardware_interface) noexcept :
        memory{ hardware_interface },
        lists{ hardware_interface },
        queue{ hardware_interface },
        tracing{ hardware_interface },
        synchronization{ hardware_interface }
    {}

    std::uint32_t pack_class(const world_asset::class_id class_id) noexcept
    {
        const world_asset::class_info* info = world_asset::avis_class_table().find(class_id);
        const double reflectivity = info != nullptr ? info->default_reflectivity : 0.0;
        return pack_attributes(class_id, static_cast<std::uint8_t>(std::lround(reflectivity * 255.0)));
    }

    std::uint32_t pack_normal(const Eigen::Vector3d& unit) noexcept
    {
        const double sum = unit.cwiseAbs().sum();
        double x = unit.x() / sum;
        double y = unit.y() / sum;
        if (unit.z() < 0.0)
        {
            const double folded_x = (1.0 - std::abs(y)) * (x >= 0.0 ? 1.0 : -1.0);
            const double folded_y = (1.0 - std::abs(x)) * (y >= 0.0 ? 1.0 : -1.0);
            x = folded_x;
            y = folded_y;
        }
        const auto snorm = [](const double value)
        { return static_cast<std::uint32_t>(std::lround(std::clamp(value, -1.0, 1.0) * 32767.0)) & 0xFFFFu; };
        return snorm(x) | (snorm(y) << 16);
    }

    shape_geometry tile_geometry(const resident_tile& tile)
    {
        shape_geometry geometry{ .positions = tile.mesh.positions,
                                 .indices = tile.mesh.indices,
                                 .name = std::format("tile {}", tile.mesh.tile.to_string()) };
        geometry.faces.reserve(tile.mesh.face_count());
        for (std::uint32_t face = 0; face < tile.mesh.face_count(); ++face)
        {
            geometry.faces.push_back(
                { .attributes = pack_attributes(tile.mesh.faces.classes[face], tile.mesh.faces.reflectivity[face]),
                  .normal = pack_normal(tile.bvh.normal(face)) });
        }
        return geometry;
    }

    shape_geometry entity_geometry(const geometry::mesh_bvh& mesh, std::string name, const bool opaque)
    {
        shape_geometry geometry{ .opaque = opaque, .name = std::move(name) };
        for (std::uint32_t face = 0; face < mesh.triangle_count(); ++face)
        {
            for (const Eigen::Vector3f& corner : mesh.triangle(face))
            {
                geometry.indices.push_back(static_cast<std::uint32_t>(geometry.positions.size()));
                geometry.positions.push_back(corner);
            }
            geometry.faces.push_back({ .normal = pack_normal(mesh.normal(face)) });
        }
        return geometry;
    }

    result<std::vector<shape_handle>>
        build_shapes(acceleration_views& views, const std::span<const shape_geometry> geometries)
    {
        std::vector<shape_handle> shapes(geometries.size());
        std::size_t next = 0;
        while (next < geometries.size())
        {
            std::vector<building> batch;
            std::vector<std::size_t> indices;
            std::uint64_t bytes = 0;
            for (; next < geometries.size() && (batch.empty() || bytes < maximum_batch_bytes); ++next)
            {
                if (geometries[next].faces.empty())
                {
                    continue;
                }
                auto prepared = prepare(views, geometries[next]);
                if (!prepared)
                {
                    return std::unexpected{ std::move(prepared).error() };
                }
                batch.push_back(std::move(*prepared));
                indices.push_back(next);
                bytes += geometry_bytes(geometries[next]);
            }
            if (batch.empty())
            {
                break;
            }
            auto built = build_batch(views, batch);
            if (!built)
            {
                return std::unexpected{ std::move(built).error() };
            }
            for (std::size_t i = 0; i < indices.size(); ++i)
            {
                shapes[indices[i]] = std::move((*built)[i]);
            }
        }
        return shapes;
    }

    result<void> tile_shapes::require(const std::span<const tile_handle> tiles)
    {
        std::erase_if(shapes_, [](const auto& item) { return item.first.expired(); });
        std::vector<tile_handle> missing;
        for (const tile_handle& tile : tiles)
        {
            if (!shapes_.contains(tile))
            {
                missing.push_back(tile);
            }
        }
        if (missing.empty())
        {
            return {};
        }
        std::vector<shape_geometry> geometries;
        for (const tile_handle& tile : missing)
        {
            geometries.push_back(tile_geometry(*tile));
        }
        auto built = build_shapes(views_, geometries);
        if (!built)
        {
            return std::unexpected{ std::move(built).error() };
        }
        for (std::size_t i = 0; i < missing.size(); ++i)
        {
            shapes_.emplace(missing[i], std::move((*built)[i]));
        }
        return {};
    }

    shape_handle tile_shapes::find(const tile_handle& tile) const
    {
        const auto found = shapes_.find(tile);
        return found != shapes_.end() ? found->second : nullptr;
    }

    acceleration_scene::acceleration_scene(const acceleration_views& views, tile_shapes& tiles, const wired_run& run) :
        views_{ views },
        tiles_{ &tiles }
    {
        for (const world_actor& actor : run.run->actors.actors())
        {
            actors_.push_back({ .extent = actor.extent, .attributes = pack_class(actor.actor_class) });
        }
        for (const wired_host& host : run.hosts)
        {
            contact_meshes_.push_back(host.vehicle->contact_bvh);
        }
    }

    // The shapes of the run's contact meshes, and of the actor boxes that appear in `state`
    result<void> acceleration_scene::require_entities(const composed_state& state)
    {
        std::vector<shape_geometry> geometries;
        std::vector<extent_key> extents;
        for (const actor_state& actor : state.actors)
        {
            if (actor.actor >= actors_.size())
            {
                continue;
            }
            const Eigen::Vector3f& extent = actors_[actor.actor].extent;
            const extent_key key{ extent.x(), extent.y(), extent.z() };
            if (!boxes_.contains(key) && std::ranges::find(extents, key) == extents.end())
            {
                extents.push_back(key);
                geometries.push_back(entity_geometry(*box_mesh(extent), "actor box", true));
            }
        }
        const std::size_t box_count = geometries.size();
        if (!vehicles_built_)
        {
            for (std::size_t host = 0; host < contact_meshes_.size(); ++host)
            {
                geometries.push_back(
                    contact_meshes_[host] ? entity_geometry(
                                                *contact_meshes_[host],
                                                std::format("contact mesh of host {}", host),
                                                !vehicles_share_bits(contact_meshes_.size())) :
                                            shape_geometry{});
            }
        }
        if (geometries.empty())
        {
            return {};
        }
        auto built = build_shapes(views_, geometries);
        if (!built)
        {
            return std::unexpected{ std::move(built).error() };
        }
        for (std::size_t i = 0; i < box_count; ++i)
        {
            boxes_.emplace(extents[i], std::move((*built)[i]));
        }
        if (!vehicles_built_)
        {
            vehicles_.assign(
                std::make_move_iterator(built->begin() + static_cast<std::ptrdiff_t>(box_count)),
                std::make_move_iterator(built->end()));
            vehicles_built_ = true;
        }
        return {};
    }

    result<void> acceleration_scene::reserve(const std::size_t instance_count)
    {
        if (instance_count <= capacity_)
        {
            return {};
        }
        const std::size_t capacity = std::max<std::size_t>({ instance_count, 2 * capacity_, 64 });
        auto packed = gpu_buffer::create(
            views_.memory,
            { .size = capacity * rhi::instance_size,
              .usage = rhi::buffer_usage::shader_resource,
              .memory = rhi::memory_type::upload,
              .debug_name = "scene instances" });
        auto records = gpu_buffer::create(
            views_.memory,
            { .size = capacity * sizeof(instance_record),
              .usage = rhi::buffer_usage::shader_resource,
              .memory = rhi::memory_type::upload,
              .debug_name = "scene instance records" });
        const rhi::build_sizes sizes = views_.tracing.sizes(
            rhi::top_level_description{ .instance_count = static_cast<std::uint32_t>(capacity),
                                        .flags = rhi::build_flags::prefer_fast_trace });
        auto scratch = gpu_buffer::create(
            views_.memory,
            { .size = sizes.scratch, .usage = rhi::buffer_usage::unordered_access, .debug_name = "scene scratch" });
        auto top_level = gpu_structure::create(views_.tracing, sizes.result, "scene top level");
        for (const result<gpu_buffer>* buffer : { &packed, &records, &scratch })
        {
            if (!*buffer)
            {
                return std::unexpected{ buffer->error() };
            }
        }
        if (!top_level)
        {
            return std::unexpected{ std::move(top_level).error() };
        }
        packed_instances_ = std::move(*packed);
        records_ = std::move(*records);
        scratch_ = std::move(*scratch);
        top_level_ = std::move(*top_level);
        capacity_ = capacity;
        return {};
    }

    result<void> acceleration_scene::submit(const composed_state& state, const record_function& record)
    {
        if (state.active_tiles)
        {
            if (auto built = tiles_->require(state.active_tiles->tiles); !built)
            {
                return built;
            }
        }
        if (auto built = require_entities(state); !built)
        {
            return built;
        }

        std::vector<rhi::instance_description> descriptions;
        std::vector<instance_record> records;
        instances_.clear();
        const auto add = [&](const shape& shape,
                             const geo::rigid_transform& to_run,
                             const std::uint8_t mask,
                             instance_record details,
                             const scene_instance& instance)
        {
            descriptions.push_back(
                { .transform = to_rows(to_run),
                  .instance_id = static_cast<std::uint32_t>(descriptions.size()),
                  .mask = mask,
                  .bottom_level = shape.structure.handle() });
            details.faces = shape.faces.srv().value;
            records.push_back(details);
            instances_.push_back(instance);
        };
        if (state.active_tiles)
        {
            for (const tile_handle& tile : state.active_tiles->tiles)
            {
                if (const shape_handle shape = tiles_->find(tile))
                {
                    add(*shape,
                        geo::rigid_transform{},
                        static_mask,
                        {},
                        { .what = scene_instance::kind::tile, .tile = tile->mesh.tile });
                }
            }
        }
        for (const actor_state& actor : state.actors)
        {
            if (actor.actor >= actors_.size())
            {
                continue;
            }
            const actor_shape& box = actors_[actor.actor];
            if (const shape_handle& shape = boxes_.at({ box.extent.x(), box.extent.y(), box.extent.z() }))
            {
                add(*shape,
                    actor.pose,
                    static_mask,
                    { .attributes = box.attributes },
                    { .what = scene_instance::kind::actor, .entity = actor.entity });
            }
        }
        const world_asset::class_info* car = world_asset::avis_class_table().find(vehicle_class_name);
        const std::uint32_t vehicle_attributes = pack_class(car != nullptr ? car->id : world_asset::class_id{ 0 });
        for (std::size_t host = 0; host < std::min(state.vehicles.size(), vehicles_.size()); ++host)
        {
            const composed_vehicle& vehicle = state.vehicles[host];
            if (vehicles_[host])
            {
                add(*vehicles_[host],
                    to_transform(vehicle.state.pose),
                    vehicle_mask(host),
                    { .attributes = vehicle_attributes,
                      .host = static_cast<std::uint32_t>(host),
                      .group = vehicle.group.index },
                    { .what = scene_instance::kind::vehicle, .entity = vehicle.entity });
            }
        }

        // The last step's submission is complete, so its memory is free
        if (auto reserved = reserve(std::max<std::size_t>(descriptions.size(), 1)); !reserved)
        {
            return reserved;
        }
        if (auto packed = views_.tracing.write_instances(descriptions, packed_instances_.bytes()); !packed)
        {
            return packed;
        }
        std::memcpy(records_.bytes().data(), records.data(), records.size() * sizeof(instance_record));

        auto list = views_.lists.acquire<rhi::queue_type::compute>("sensors");
        if (!list)
        {
            return std::unexpected{ std::move(list).error() };
        }
        list->build(
            top_level_.handle(),
            rhi::top_level_description{ .instances = packed_instances_.address(),
                                        .instance_count = static_cast<std::uint32_t>(descriptions.size()),
                                        .flags = rhi::build_flags::prefer_fast_trace },
            scratch_.address());
        barrier(
            *list,
            rhi::access_states::acceleration_structure_build,
            rhi::access_states::acceleration_structure_compute_read);
        if (auto recorded =
                record({ .commands = *list, .top_level = top_level_.shader_resource(), .instances = records_.srv() });
            !recorded)
        {
            return recorded;
        }
        return submit_and_wait(views_, std::move(*list));
    }
} // namespace avis::world::sensors
