#ifndef AVIS_WORKBENCH_SIMULATION_STREAMED_ENTITY_INDEX_H
#define AVIS_WORKBENCH_SIMULATION_STREAMED_ENTITY_INDEX_H

// The streamed entities' ids (docs/design/08-scene-management.md §2, §3.1): entity_id → entt::entity, for what the
// scene streams created and nothing else. scene_applier keeps it in step with the scene; an entry whose entity is gone
// (*Reset*) is never returned.
//
// Owned and used by the simulation thread.

#include "avis/network/protocol/common_types.h"
#include "avis/scene/scene.h"

#include <cstddef>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace avis::workbench::simulation
{
    class streamed_entity_index
    {
    public:
        std::optional<scene::entity> find(const scene::scene& scene, const network::protocol::entity_id id) const
        {
            const auto found = entities_.find(id);
            return found != entities_.end() && scene.alive(found->second) ? std::optional{ found->second } :
                                                                            std::nullopt;
        }

        // Also for one whose entity is gone
        bool contains(const network::protocol::entity_id id) const
        {
            return entities_.contains(id);
        }

        void insert(const network::protocol::entity_id id, const scene::entity entity)
        {
            entities_.insert_or_assign(id, entity);
        }

        // Whether it was there; destroy_entity's list also has the helpers, which never are
        bool erase(const network::protocol::entity_id id)
        {
            return entities_.erase(id) != 0;
        }

        // The ids of a host's entities, in no order
        std::vector<network::protocol::entity_id>
            of(const network::protocol::entity_source source, const std::uint8_t host_index) const
        {
            std::vector<network::protocol::entity_id> ids;
            for (const auto& [id, entity] : entities_)
            {
                if (network::protocol::source_of(id) == source && network::protocol::host_index_of(id) == host_index)
                {
                    ids.push_back(id);
                }
            }
            return ids;
        }

        std::size_t size() const noexcept
        {
            return entities_.size();
        }

        void clear() noexcept
        {
            entities_.clear();
        }

    private:
        std::unordered_map<network::protocol::entity_id, scene::entity> entities_;
    };
} // namespace avis::workbench::simulation

#endif
