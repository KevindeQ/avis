#include "avis/network/protocol/scene_stream.h"

#include "avis/network/error.h"

#include <cstddef>
#include <format>
#include <unordered_map>
#include <unordered_set>

namespace avis::network::protocol
{
    result<void> validate(const transform_update& update)
    {
        std::unordered_set<entity_id> moved;
        moved.reserve(update.transforms.size());
        for (const transform_entry& entry : update.transforms)
        {
            moved.insert(entry.entity);
        }
        for (const entity_id id : update.discontinuous)
        {
            if (!moved.contains(id))
            {
                return std::unexpected{ make_error(
                    protocol_error_kind::invalid_value,
                    std::format(
                        "transform_update of step {}: discontinuous entity {:#x} isn't in transforms",
                        update.step_index,
                        id)) };
            }
        }
        return {};
    }

    result<void> validate(const entity_update& update)
    {
        // Where each entity is created in this message
        std::unordered_map<entity_id, std::size_t> created_at;
        for (std::size_t index = 0; index < update.operations.size(); ++index)
        {
            const entity_operation& operation = update.operations[index];
            if (operation.kind == entity_operation_kind::create)
            {
                created_at.try_emplace(operation.entity, index);
            }
        }

        for (std::size_t index = 0; index < update.operations.size(); ++index)
        {
            const entity_operation& operation = update.operations[index];
            if (operation.kind != entity_operation_kind::create)
            {
                continue;
            }
            const auto fail = [&](const std::string_view what)
            {
                return std::unexpected{ make_error(
                    protocol_error_kind::invalid_value,
                    std::format(
                        "entity_update of step {}, operation {} (entity {:#x}): {}",
                        update.step_index,
                        index,
                        operation.entity,
                        what)) };
            };

            if (operation.entity == no_entity)
            {
                return fail("entity 0 is the world root and can't be created");
            }
            if (operation.parent == operation.entity)
            {
                return fail("an entity can't be its own parent");
            }
            if (operation.category == entity_category::vehicle && operation.parent != no_entity)
            {
                return fail(std::format("a vehicle must be a root entity, but its parent is {:#x}", operation.parent));
            }
            if (operation.parent != no_entity)
            {
                const auto parent = created_at.find(operation.parent);
                if (parent != created_at.end() && parent->second > index)
                {
                    return fail(
                        std::format(
                            "its parent {:#x} is created later, in operation {}", operation.parent, parent->second));
                }
            }
        }
        return {};
    }
} // namespace avis::network::protocol
