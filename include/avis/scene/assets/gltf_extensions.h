#ifndef AVIS_SCENE_ASSETS_GLTF_EXTENSIONS_H
#define AVIS_SCENE_ASSETS_GLTF_EXTENSIONS_H

// The glTF importer's extension hook (docs/design/08-scene-management.md §5.1, D-305): Avis's own glTF extensions are
// listed in extensionsUsed only, so fastgltf loads the file without knowing them and keeps none of their JSON. The
// importer reads each registered extension's object from the document's JSON itself (simdjson), and hands it to the
// handler registered under its name, with the mesh and primitive it belongs to and a reader for the file's accessors.
// What the handler returns is kept with the loaded asset set (gltf_asset_set::extension).
//
// Only extension objects on mesh primitives are handed over; other places are ignored. An extension in
// extensionsRequired that the importer doesn't support fails with gltf_unsupported, registered or not: fastgltf refuses
// the file before the hook runs.

#include "avis/error.h"
#include "avis/scene/assets/mesh_data.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <typeindex>
#include <utility>
#include <vector>

namespace avis::scene
{
    // Reads the elements of the file's accessors for a handler, after checking their type. Valid during the handler's
    // call only.
    class gltf_accessor_reader
    {
    public:
        virtual ~gltf_accessor_reader() = default;

        // A SCALAR accessor of UNSIGNED_BYTE components (normalized or not), sparse accessors included. gltf_invalid
        // when the accessor doesn't exist or has another type.
        virtual result<std::vector<std::uint8_t>> read_u8(std::size_t accessor) const = 0;
    };

    // One extension object of a mesh primitive, as handed to its handler
    struct gltf_primitive_extension
    {
        std::string_view name; // the extension's name
        std::string_view json; // its object, minified JSON
        std::string_view file; // the glTF file, for messages
        std::size_t mesh = 0; // the glTF mesh: also the index into gltf_asset_set::meshes
        std::size_t primitive = 0; // within the mesh: also the index into mesh_data::primitives
        mesh_topology topology = mesh_topology::triangles;

        // The imported primitive's triangles, 0 unless its topology is triangles. Strips and fans become lists and a
        // trailing incomplete triangle is dropped, so triangle i is glTF's triangle i.
        std::size_t triangle_count = 0;

        const gltf_accessor_reader* accessors = nullptr; // never null during the call
    };

    // What a handler returned for one primitive, kept with the asset set
    struct gltf_extension_data
    {
        std::string extension;
        std::size_t mesh = 0;
        std::size_t primitive = 0;
        std::type_index type{ typeid(void) };
        std::shared_ptr<const void> value;
    };

    // The handlers a load_gltf uses, by extension name. A value: copied into each load. A handler is called on a
    // parallel worker and may be called by several loads at once, so it must be safe to call concurrently; it must
    // be pure, since a deduplicated load returns the earlier load's results without calling it.
    class gltf_extension_handlers
    {
    public:
        // Registers `handler`, callable as result<T>(const gltf_primitive_extension&), for the extension `name`,
        // replacing an earlier one. An error fails the load with that error.
        template<typename T, typename Handler>
        gltf_extension_handlers& add(std::string name, Handler handler)
        {
            handlers_.insert_or_assign(
                std::move(name),
                erased_handler{ [handler = std::move(handler)](const gltf_primitive_extension& extension)
                                    -> result<std::pair<std::type_index, std::shared_ptr<const void>>>
                                {
                                    result<T> value = handler(extension);
                                    if (!value)
                                    {
                                        return std::unexpected(std::move(value.error()));
                                    }
                                    return std::pair<std::type_index, std::shared_ptr<const void>>{
                                        std::type_index{ typeid(T) }, std::make_shared<const T>(std::move(*value))
                                    };
                                } });
            return *this;
        }

        [[nodiscard]] bool empty() const noexcept
        {
            return handlers_.empty();
        }

        [[nodiscard]] bool contains(std::string_view name) const noexcept;

        // The registered names, sorted
        [[nodiscard]] std::vector<std::string> names() const;

        // Calls the handler registered for extension.name; logic_error when there's none
        result<gltf_extension_data> handle(const gltf_primitive_extension& extension) const;

    private:
        using erased_handler = std::function<result<std::pair<std::type_index, std::shared_ptr<const void>>>(
            const gltf_primitive_extension&)>;

        std::map<std::string, erased_handler, std::less<>> handlers_;
    };
} // namespace avis::scene

#endif
