#ifndef AVIS_VISUALIZER_RENDERING_RENDERER_SHADERS_H
#define AVIS_VISUALIZER_RENDERING_RENDERER_SHADERS_H

// The scene renderer's shaders (docs/design/11-renderer.md §13, 12a §5): their ids and where they're deployed. The
// startup load, which reads manifest.yaml, is the Visualizer's (shaders/renderer_shader_loading.h); the renderer takes
// the loaded graphics::shader_library.

#include "rendering/render_settings.h"

#include <array>
#include <filesystem>
#include <string_view>

namespace avis::visualizer::rendering
{
    // The ids of every renderer shader, as avis_add_shaders names them: <file>.<entry>[.<permutation>].<stage>. Each
    // pass family adds its own as it comes (docs/tasks/11-renderer.md); the startup test checks that they all load.
    // The scene passes' vertex and pixel shaders aren't listed: pipeline_variant_registry builds their ids from a
    // pipeline set's key, and pipeline_variant_shader_ids() lists them (11.7).
    namespace shader_ids
    {
        // Declares every binding of bindless.hlsli, for the binding_layout check (11 §13)
        inline constexpr std::string_view binding_probe = "binding_probe.main.cs";

        // One mip of a decoded texture's chain, a 2 × 2 box in linear space (11.4)
        inline constexpr std::string_view generate_mips = "generate_mips.main.cs";

        // linear_depth and mip 0 of depth_mips from the depth buffer, and one further mip of depth_mips (11.10)
        inline constexpr std::string_view linearize_depth = "linearize_depth.main.cs";
        inline constexpr std::string_view depth_mips = "depth_mips.main.cs";
        // The light clusters' bounds and their lights (11.11)
        inline constexpr std::string_view cluster_build = "clusters.build_main.cs";
        inline constexpr std::string_view light_cull = "clusters.cull_main.cs";
        // GTAO and its edge-aware denoise (11.13)
        inline constexpr std::string_view gtao = "gtao.main.cs";
        inline constexpr std::string_view gtao_denoise = "gtao.denoise_main.cs";
        // hdr_color from the G-buffer, the lights and the baked environment (11.11)
        inline constexpr std::string_view deferred_lighting = "deferred_lighting.main.cs";
        // The sky where nothing was drawn (11.11)
        inline constexpr std::string_view sky_vertex = "sky.vertex_main.vs";
        inline constexpr std::string_view sky_pixel = "sky.pixel_main.ps";
        // The environment bake: the sky cubemap, the prefiltered cubemap, the SH9 irradiance, the BRDF LUT (11.11)
        inline constexpr std::string_view environment_sky = "environment_bake.sky_main.cs";
        inline constexpr std::string_view environment_prefilter = "environment_bake.prefilter_main.cs";
        inline constexpr std::string_view environment_irradiance = "environment_bake.irradiance_main.cs";
        inline constexpr std::string_view brdf_lut = "environment_bake.brdf_lut_main.cs";
        // The TAA resolve into the view's history (11.15)
        inline constexpr std::string_view taa = "taa.main.cs";
        // Automatic exposure: taa_output's histogram, then the adaptation (also the manual exposure and the
        // reset, 11.16)
        inline constexpr std::string_view exposure_histogram = "exposure.histogram_main.cs";
        inline constexpr std::string_view exposure_adapt = "exposure.adapt_main.cs";
        // ldr_color from taa_output: ACES or AgX, sRGB and the blue-noise dither (11.16)
        inline constexpr std::string_view tonemap = "tonemap.main.cs";
        // The selection outline into ldr_color, from selection_mask (11.17)
        inline constexpr std::string_view selection_outline = "selection_outline.main.cs";
        // The pick window around a click, from picking_id (11.19)
        inline constexpr std::string_view pick_window = "pick_window.main.cs";
        // The debug blit into ldr_color and the pixel inspector's texel (11.20)
        inline constexpr std::string_view debug_blit_vertex = "debug_blit.vertex_main.vs";
        inline constexpr std::string_view debug_blit_pixel = "debug_blit.pixel_main.ps";
        inline constexpr std::string_view debug_inspect = "debug_blit.inspect_main.cs";
        // A view's light cluster counters, for debug_information (11.20)
        inline constexpr std::string_view cluster_statistics = "cluster_statistics.main.cs";
        // A custom screenshot's sub-frames into its accumulation texture, and their average (11.21)
        inline constexpr std::string_view screenshot_accumulate = "screenshot.accumulate_main.cs";
        inline constexpr std::string_view screenshot_resolve = "screenshot.resolve_main.cs";

        inline constexpr std::array all{ binding_probe,
                                         generate_mips,
                                         linearize_depth,
                                         depth_mips,
                                         cluster_build,
                                         light_cull,
                                         gtao,
                                         gtao_denoise,
                                         deferred_lighting,
                                         sky_vertex,
                                         sky_pixel,
                                         environment_sky,
                                         environment_prefilter,
                                         environment_irradiance,
                                         brdf_lut,
                                         taa,
                                         exposure_histogram,
                                         exposure_adapt,
                                         tonemap,
                                         selection_outline,
                                         pick_window,
                                         debug_blit_vertex,
                                         debug_blit_pixel,
                                         debug_inspect,
                                         cluster_statistics,
                                         screenshot_accumulate,
                                         screenshot_resolve };
    } // namespace shader_ids

    // Where the build deploys the shaders, relative to the executable's directory
    inline constexpr std::string_view default_shader_subdirectory = "data/shaders/visualizer";

    // render.shader_directory when set (a relative one is relative to the executable's directory), otherwise
    // <executable directory>/data/shaders/visualizer (11 §14)
    std::filesystem::path
        resolve_shader_directory(const render_settings& settings, const std::filesystem::path& executable_directory);
} // namespace avis::visualizer::rendering

#endif
