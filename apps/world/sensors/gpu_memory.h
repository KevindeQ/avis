#ifndef AVIS_WORLD_SENSORS_GPU_MEMORY_H
#define AVIS_WORLD_SENSORS_GPU_MEMORY_H

// Owners of the sensors' GPU buffers and acceleration structures. The RHI defers a destroyed one until the GPU is done
// with it, so an owner may go at any time, but before the device.

#include "avis/error.h"
#include "avis/rhi/ray_tracing.h"
#include "avis/rhi/resources.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace avis::world::sensors
{
    class gpu_buffer
    {
    public:
        gpu_buffer() noexcept = default; // none

        static result<gpu_buffer> create(rhi::resources memory, const rhi::buffer_description& description)
        {
            auto created = memory.create_buffer(description);
            if (!created)
            {
                return std::unexpected{ std::move(created).error() };
            }
            gpu_buffer buffer;
            buffer.memory_ = memory;
            buffer.handle_ = *created;
            return buffer;
        }

        gpu_buffer(gpu_buffer&& other) noexcept :
            memory_{ std::exchange(other.memory_, std::nullopt) },
            handle_{ std::exchange(other.handle_, {}) }
        {}

        gpu_buffer& operator=(gpu_buffer&& other) noexcept
        {
            std::swap(memory_, other.memory_);
            std::swap(handle_, other.handle_);
            return *this;
        }

        gpu_buffer(const gpu_buffer&) = delete;
        gpu_buffer& operator=(const gpu_buffer&) = delete;

        ~gpu_buffer()
        {
            if (memory_)
            {
                memory_->destroy(handle_);
            }
        }

        rhi::buffer_handle handle() const noexcept
        {
            return handle_;
        }

        rhi::gpu_address address() const
        {
            return memory_->buffer_address(handle_);
        }

        rhi::bindless_index srv() const
        {
            return memory_->srv(handle_);
        }

        rhi::bindless_index uav() const
        {
            return memory_->uav(handle_);
        }

        std::span<std::byte> bytes() const // upload and readback buffers
        {
            return memory_->mapped_bytes(handle_);
        }

    private:
        std::optional<rhi::resources> memory_; // empty for none
        rhi::buffer_handle handle_;
    };

    class gpu_structure
    {
    public:
        gpu_structure() noexcept = default; // none

        static result<gpu_structure>
            create(rhi::ray_tracing tracing, const std::uint64_t size, const std::string_view name)
        {
            auto created = tracing.create(size, name);
            if (!created)
            {
                return std::unexpected{ std::move(created).error() };
            }
            gpu_structure structure;
            structure.tracing_ = tracing;
            structure.handle_ = *created;
            return structure;
        }

        gpu_structure(gpu_structure&& other) noexcept :
            tracing_{ std::exchange(other.tracing_, std::nullopt) },
            handle_{ std::exchange(other.handle_, {}) }
        {}

        gpu_structure& operator=(gpu_structure&& other) noexcept
        {
            std::swap(tracing_, other.tracing_);
            std::swap(handle_, other.handle_);
            return *this;
        }

        gpu_structure(const gpu_structure&) = delete;
        gpu_structure& operator=(const gpu_structure&) = delete;

        ~gpu_structure()
        {
            if (tracing_)
            {
                tracing_->destroy(handle_);
            }
        }

        rhi::acceleration_structure_handle handle() const noexcept
        {
            return handle_;
        }

        std::uint64_t size() const
        {
            return tracing_ ? tracing_->size(handle_) : 0;
        }

        rhi::bindless_index shader_resource() const
        {
            return tracing_->shader_resource(handle_);
        }

    private:
        std::optional<rhi::ray_tracing> tracing_; // empty for none
        rhi::acceleration_structure_handle handle_;
    };
} // namespace avis::world::sensors

#endif
