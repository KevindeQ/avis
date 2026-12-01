#include "representation/gltf_models.h"

#include "avis/log.h"

#include <stdexec/execution.hpp>

namespace avis::workbench::representation
{
    namespace
    {
        constexpr const char* logger_name = "workbench";
    } // namespace

    gltf_models::~gltf_models()
    {
        loads_.request_stop();
        stdexec::sync_wait(loads_.on_empty());
        for (outcome& finished : finished_)
        {
            if (finished.second)
            {
                assets_.release_all(*finished.second);
            }
        }
        for (const auto& [hash, loaded] : models_)
        {
            if (loaded.set)
            {
                assets_.release_all(*loaded.set);
            }
        }
    }

    const scene::gltf_asset_set* gltf_models::find(const std::uint64_t hash, const std::filesystem::path& path)
    {
        const auto [found, added] = models_.try_emplace(hash);
        model& wanted = found->second;
        if (wanted.set)
        {
            return &*wanted.set;
        }
        if (wanted.loading || path.empty() || (!added && wanted.path == path))
        {
            return nullptr;
        }
        wanted.path = path;
        wanted.loading = true;
        ++pending_;
        loads_.spawn(
            assets_.load_gltf(path, {}, hash) |
            stdexec::then([this, hash](scene::gltf_asset_set set) noexcept { finish(hash, std::move(set)); }) |
            stdexec::upon_error([this, hash](error failure) noexcept
                                { finish(hash, std::unexpected{ std::move(failure) }); }));
        return nullptr;
    }

    bool gltf_models::poll()
    {
        std::vector<outcome> finished;
        {
            const std::scoped_lock lock{ mutex_ };
            finished.swap(finished_);
        }
        bool loaded = false;
        for (auto& [hash, set] : finished)
        {
            model& wanted = models_[hash];
            wanted.loading = false;
            --pending_;
            if (set)
            {
                wanted.set.emplace(std::move(*set));
                loaded = true;
            }
            else
            {
                const std::u8string path = wanted.path.u8string();
                log::get(logger_name)
                    ->error(
                        "representation: the model '{}' can't be loaded, so its proxy is drawn: {}",
                        std::string{ path.begin(), path.end() },
                        set.error());
            }
        }
        return loaded;
    }

    void gltf_models::finish(const std::uint64_t hash, result<scene::gltf_asset_set> loaded) noexcept
    {
        const std::scoped_lock lock{ mutex_ };
        finished_.emplace_back(hash, std::move(loaded));
    }
} // namespace avis::workbench::representation
