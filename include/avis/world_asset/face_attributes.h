#ifndef AVIS_WORLD_ASSET_FACE_ATTRIBUTES_H
#define AVIS_WORLD_ASSET_FACE_ATTRIBUTES_H

// The AVIS_face_attributes glTF extension (docs/design/04a-mesh-world.md §6.2 and its appendix A, D-305): per-face
// attributes of a world tile, since glTF has only per-vertex ones. On a mesh primitive with triangles:
//
//   "extensions": { "AVIS_face_attributes": { "class": 3, "material": 4, "reflectivity": 5, "flags": 6 } }
//
// Each member is the index of a SCALAR UNSIGNED_BYTE accessor with one element per triangle, in glTF's triangle order:
//   class         a class id of the class table (class_table.h)
//   material      0 = the class's default material; other values are reserved for a pack's material table
//   reflectivity  lidar reflectivity, 0–255 for 0–1
//   flags         bit 0 filled (hole-filled, not observed), bit 1 changed (differs from an earlier cell version); the
//                 other bits are reserved: writers set them to 0, readers ignore them
// Other members of the object are ignored. The extension is listed in extensionsUsed only, never in
// extensionsRequired.

#include "avis/error.h"
#include "avis/scene/assets/gltf_extensions.h"
#include "avis/world_asset/class_table.h"

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace avis::world_asset
{
    inline constexpr std::string_view face_attributes_extension = "AVIS_face_attributes";

    // Bits of face_attributes::flags
    inline constexpr std::uint8_t face_filled = 1u << 0;
    inline constexpr std::uint8_t face_changed = 1u << 1;

    // One primitive's attributes, one element per triangle
    struct face_attributes
    {
        std::vector<class_id> classes;
        std::vector<std::uint8_t> materials;
        std::vector<std::uint8_t> reflectivity; // 0–255 for 0–1
        std::vector<std::uint8_t> flags; // face_filled, face_changed

        [[nodiscard]] std::size_t size() const noexcept
        {
            return classes.size();
        }

        [[nodiscard]] float reflectivity_of(const std::size_t triangle) const noexcept
        {
            return static_cast<float>(reflectivity[triangle]) / 255.0f;
        }

        [[nodiscard]] bool filled(const std::size_t triangle) const noexcept
        {
            return (flags[triangle] & face_filled) != 0;
        }

        [[nodiscard]] bool changed(const std::size_t triangle) const noexcept
        {
            return (flags[triangle] & face_changed) != 0;
        }

        friend bool operator==(const face_attributes&, const face_attributes&) = default;
    };

    // Reads one primitive's AVIS_face_attributes. face_attributes_invalid when the object isn't as above, the
    // primitive doesn't have triangles, an accessor isn't SCALAR UNSIGNED_BYTE, an array's count differs from the
    // primitive's triangle count, or a class id isn't in `table`.
    result<face_attributes>
        read_face_attributes(const scene::gltf_primitive_extension& extension, const class_table& table);

    // Registers read_face_attributes for AVIS_face_attributes; the loaded set then has a face_attributes per primitive
    // that carries the extension (gltf_asset_set::extension<face_attributes>). `table` must outlive the loads.
    void add_face_attributes_handler(
        scene::gltf_extension_handlers& handlers, const class_table& table = avis_class_table());
} // namespace avis::world_asset

#endif
