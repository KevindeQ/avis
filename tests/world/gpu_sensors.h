#ifndef AVIS_TESTS_WORLD_GPU_SENSORS_H
#define AVIS_TESTS_WORLD_GPU_SENSORS_H

// What GPU sensor models need, for tests (docs/tasks/19-world.md §19.12): a device with the debug layer (a message
// fails the test), the thread that drives its completions, the World's built shaders, raycast_mesh's pipeline and the
// tiles' shapes. Needs avis::runtime with a free application thread.

#include "helpers/rhi_fixture.h"
#include "shader_loading/shader_directory_loading.h"
#include "world/sensors/acceleration_scene.h"
#include "world/sensors/raycast_mesh.h"
#include "world/step_wiring.h"

#include "avis/graphics/gpu_completion_thread.h"
#include "avis/graphics/shader_library.h"
#include "avis/rhi/completion_driver.h"
#include "avis/rhi/render_hardware_interface.h"
#include "avis/runtime.h"

#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <optional>

namespace avis::tests
{
    class gpu_sensors
    {
    public:
        // Skips the test without DXR 1.1
        gpu_sensors()
        {
            if (rhi_->capabilities().raytracing != rhi::raytracing_tier::tier_1_1)
            {
                SKIP("the adapter has no ray tracing tier 1.1");
            }
            auto thread =
                graphics::gpu_completion_thread::create(runtime::thread_pool(), rhi::completion_driver{ *rhi_ });
            REQUIRE(thread.has_value());
            thread_ = std::move(*thread);
            auto shaders = shader_loading::load_shader_directory_now(
                runtime::io_context(), AVIS_TEST_WORLD_SHADER_DIRECTORY, "were they built?", "the World's shaders");
            REQUIRE(shaders.has_value());
            auto created = world::sensors::raycast_mesh_gpu::create(*rhi_, *shaders);
            REQUIRE(created.has_value());
            raycast_mesh_ = *created;
            tiles_.emplace(views());
        }

        // The completion thread stops before the device goes
        ~gpu_sensors()
        {
            tiles_.reset();
            rhi_->wait_idle();
            thread_.reset();
        }

        gpu_sensors(const gpu_sensors&) = delete;
        gpu_sensors& operator=(const gpu_sensors&) = delete;

        world::sensors::acceleration_views views()
        {
            return world::sensors::acceleration_views{ *rhi_ };
        }

        const world::sensors::raycast_mesh_gpu& raycast_mesh() const
        {
            return *raycast_mesh_;
        }

        world::sensors::tile_shapes& tiles()
        {
            return *tiles_;
        }

        std::unique_ptr<world::sensors::acceleration_scene> scene(const world::wired_run& run)
        {
            return std::make_unique<world::sensors::acceleration_scene>(views(), *tiles_, run);
        }

        bool software() const
        {
            return software_;
        }

    private:
        test_rhi rhi_;
        bool software_ = rhi_->capabilities().software_adapter;
        std::unique_ptr<graphics::gpu_completion_thread> thread_;
        std::optional<world::sensors::raycast_mesh_gpu> raycast_mesh_;
        std::optional<world::sensors::tile_shapes> tiles_;
    };
} // namespace avis::tests

#endif
