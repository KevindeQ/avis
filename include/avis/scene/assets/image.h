#ifndef AVIS_SCENE_ASSETS_IMAGE_H
#define AVIS_SCENE_ASSETS_IMAGE_H

// PNG and JPEG decoding for textures that don't come from a glTF file, such as the Visualizer's label font atlas
// (docs/design/08-scene-management.md §8.1, §5.3). WIC stays private (lib/avis/scene/assets/wic_decoder.h).

#include "avis/error.h"
#include "avis/scene/assets/texture_data.h"

#include <cstddef>
#include <span>
#include <string_view>

namespace avis::scene
{
    // Decodes the first frame into tightly packed RGBA8: rgba8_srgb when `srgb` is set, rgba8_unorm otherwise, with
    // generate_mips set (clear it to keep one mip). A failure is error_domain::scene image_decode_failed, with
    // `description` (what the image is, where it came from) in the message. Runs on any thread.
    result<texture_data> decode_image(std::span<const std::byte> bytes, bool srgb, std::string_view description);
} // namespace avis::scene

#endif
