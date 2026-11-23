#include "avis/scene/assets/gltf_extensions.h"

#include <format>

namespace avis::scene
{
    bool gltf_extension_handlers::contains(const std::string_view name) const noexcept
    {
        return handlers_.find(name) != handlers_.end();
    }

    std::vector<std::string> gltf_extension_handlers::names() const
    {
        std::vector<std::string> names;
        names.reserve(handlers_.size());
        for (const auto& [name, handler] : handlers_)
        {
            names.push_back(name);
        }
        return names; // std::map keeps them sorted
    }

    result<gltf_extension_data> gltf_extension_handlers::handle(const gltf_primitive_extension& extension) const
    {
        const auto found = handlers_.find(extension.name);
        if (found == handlers_.end())
        {
            return std::unexpected(make_error(
                generic_error_kind::logic_error,
                std::format("no handler is registered for the glTF extension {}", extension.name)));
        }
        auto value = found->second(extension);
        if (!value)
        {
            return std::unexpected(std::move(value.error()));
        }
        return gltf_extension_data{ .extension = std::string{ extension.name },
                                    .mesh = extension.mesh,
                                    .primitive = extension.primitive,
                                    .type = value->first,
                                    .value = std::move(value->second) };
    }
} // namespace avis::scene
