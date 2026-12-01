#ifndef AVIS_WORKBENCH_REPRESENTATION_GLTF_MODELS_H
#define AVIS_WORKBENCH_REPRESENTATION_GLTF_MODELS_H

// The glTF files mesh_asset display shapes name by hash (docs/design/08-scene-management.md §3, 02 §6.2): a hosted
// vehicle's display model or contact mesh. Each is loaded once, through the asset cache and on its IO context and
// parallel workers, and kept for this object's life. The file must still have the hash: a file changed since the run's
// files were read is an error, never another model.
//
// Threads: the simulation thread's. The loads complete elsewhere and wait for poll().

#include "avis/error.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/assets/gltf.h"

#include <exec/async_scope.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace avis::workbench::representation
{
    class gltf_models
    {
    public:
        // The cache outlives this object
        explicit gltf_models(scene::asset_cache& assets) : assets_{ assets } {}

        ~gltf_models(); // stops the loads, waits for them and releases the models

        gltf_models(const gltf_models&) = delete;
        gltf_models& operator=(const gltf_models&) = delete;

        // The model, or null while it loads and when it can't be loaded. The first call starts the load; one for a
        // model that failed tries again when the path is another.
        const scene::gltf_asset_set* find(std::uint64_t hash, const std::filesystem::path& path);

        // Takes the loads that finished, logging the failures; whether a model came in
        bool poll();

        // Loads running or not polled yet
        std::size_t pending() const noexcept
        {
            return pending_;
        }

    private:
        struct model
        {
            std::filesystem::path path;
            bool loading = false;
            std::optional<scene::gltf_asset_set> set;
        };

        using outcome = std::pair<std::uint64_t, result<scene::gltf_asset_set>>;

        void finish(std::uint64_t hash, result<scene::gltf_asset_set> loaded) noexcept;

        scene::asset_cache& assets_;
        std::unordered_map<std::uint64_t, model> models_;
        std::size_t pending_ = 0;

        std::mutex mutex_;
        std::vector<outcome> finished_;

        exec::async_scope loads_;
    };
} // namespace avis::workbench::representation

#endif
