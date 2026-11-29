#ifndef AVIS_DRIVER_HOST_MODEL_REGISTRY_H
#define AVIS_DRIVER_HOST_MODEL_REGISTRY_H

// The host's built-in models (docs/design/05a-driver-host.md §3): each model's .cpp registers its info during static
// initialisation,
//
//     constexpr model_info info{ .name = "example_lane_follower", … };
//     AVIS_REGISTER_MODEL(info);
//
// in an object library, whose objects the linker keeps whether or not anything refers to them (a static library's would
// be dropped). Two models with the same name are caught by a test over the registry, as is a malformed schema.
//
// Thread: filled before main; read-only afterwards, from any thread.

#include "driver_host/model/model.h"

#include <span>
#include <string_view>
#include <vector>

namespace avis::driver_host::model
{
    class model_registry
    {
    public:
        // Keeps the pointer: `info` has static storage
        void add(const model_info& info);

        // nullptr when there's no model of that name
        const model_info* find(std::string_view name) const noexcept;

        // In name order
        std::span<const model_info* const> all() const noexcept
        {
            return models_;
        }

    private:
        std::vector<const model_info*> models_; // sorted by name
    };

    // The registered models
    const model_registry& built_in_models();

    namespace detail
    {
        struct registration
        {
            explicit registration(const model_info& info);
        };
    } // namespace detail
} // namespace avis::driver_host::model

#define AVIS_REGISTER_MODEL_CONCATENATE_(a, b) a##b
#define AVIS_REGISTER_MODEL_NAME_(line) AVIS_REGISTER_MODEL_CONCATENATE_(avis_model_registration_, line)

// `info` must be constexpr, so it's there whatever the order of static initialisation. At namespace scope in a .cpp.
#define AVIS_REGISTER_MODEL(info)                                                                                  \
    static_assert(!(info).name.empty() && (info).create != nullptr, "a model needs a name and a create function"); \
    static const ::avis::driver_host::model::detail::registration AVIS_REGISTER_MODEL_NAME_(__LINE__)              \
    {                                                                                                              \
        info                                                                                                       \
    }

#endif
