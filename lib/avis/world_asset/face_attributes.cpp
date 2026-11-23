#include "avis/world_asset/face_attributes.h"

#include "avis/world_asset/error.h"

#include <array>
#include <format>
#include <limits>
#include <simdjson.h>
#include <string>
#include <utility>

namespace avis::world_asset
{
    namespace
    {
        avis::error invalid(const scene::gltf_primitive_extension& extension, const std::string_view message)
        {
            return make_error(
                world_asset_error_kind::face_attributes_invalid,
                std::format(
                    "glTF '{}', mesh {}, primitive {}: {}: {}",
                    extension.file,
                    extension.mesh,
                    extension.primitive,
                    face_attributes_extension,
                    message));
        }
    } // namespace

    result<face_attributes>
        read_face_attributes(const scene::gltf_primitive_extension& extension, const class_table& table)
    {
        if (extension.topology != scene::mesh_topology::triangles)
        {
            return std::unexpected(invalid(extension, "the primitive doesn't have triangles"));
        }

        simdjson::dom::parser parser;
        const simdjson::padded_string json{ extension.json };
        simdjson::dom::object object;
        if (parser.parse(json).get_object().get(object) != simdjson::SUCCESS)
        {
            return std::unexpected(invalid(extension, "the extension isn't a JSON object"));
        }

        face_attributes attributes;
        const std::array<std::pair<std::string_view, std::vector<std::uint8_t>*>, 4> members{ {
            { "class", &attributes.classes },
            { "material", &attributes.materials },
            { "reflectivity", &attributes.reflectivity },
            { "flags", &attributes.flags },
        } };
        for (const auto& [member, target] : members)
        {
            std::uint64_t accessor = 0;
            const simdjson::error_code found = object[member].get_uint64().get(accessor);
            if (found == simdjson::NO_SUCH_FIELD)
            {
                return std::unexpected(invalid(extension, std::format("'{}' is missing", member)));
            }
            if (found != simdjson::SUCCESS || accessor > std::numeric_limits<std::uint32_t>::max())
            {
                return std::unexpected(invalid(extension, std::format("'{}' isn't an accessor index", member)));
            }
            result<std::vector<std::uint8_t>> values = extension.accessors->read_u8(static_cast<std::size_t>(accessor));
            if (!values)
            {
                return std::unexpected(invalid(extension, std::format("'{}': {}", member, values.error().message)));
            }
            if (values->size() != extension.triangle_count)
            {
                return std::unexpected(invalid(
                    extension,
                    std::format(
                        "'{}' has {} elements, the primitive has {} triangles",
                        member,
                        values->size(),
                        extension.triangle_count)));
            }
            *target = std::move(*values);
        }

        for (std::size_t triangle = 0; triangle < attributes.classes.size(); ++triangle)
        {
            if (table.find(attributes.classes[triangle]) == nullptr)
            {
                return std::unexpected(invalid(
                    extension,
                    std::format(
                        "triangle {} has the class {}, which isn't in the class table (version {})",
                        triangle,
                        attributes.classes[triangle],
                        table.version())));
            }
        }
        return attributes;
    }

    void add_face_attributes_handler(scene::gltf_extension_handlers& handlers, const class_table& table)
    {
        handlers.add<face_attributes>(
            std::string{ face_attributes_extension },
            [table = &table](const scene::gltf_primitive_extension& extension)
            { return read_face_attributes(extension, *table); });
    }
} // namespace avis::world_asset
