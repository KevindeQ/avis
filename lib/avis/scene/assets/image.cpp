#include "avis/scene/assets/image.h"

#include "wic_decoder.h"

namespace avis::scene
{
    result<texture_data>
        decode_image(const std::span<const std::byte> bytes, const bool srgb, const std::string_view description)
    {
        return detail::decode_image(bytes, srgb, description);
    }
} // namespace avis::scene
