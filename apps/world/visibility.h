#ifndef AVIS_WORLD_VISIBILITY_H
#define AVIS_WORLD_VISIBILITY_H

// Visibility groups (docs/design/05-world.md §6.3): hosts in one group see each other's vehicles in their sensors and
// ideal_objects and contact each other; across groups they're ghosts. Actors and the static world belong to every
// group. The groups are the load request's names, numbered in the order they first appear among the hosts, so the
// numbering is the same on every run of the scenario. Pure: no thread.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace avis::world
{
    // A group of the run, or every group (actors and the static world)
    struct visibility_group
    {
        static constexpr std::uint16_t every_index = 0xFFFF;

        std::uint16_t index = every_index;

        static constexpr visibility_group every() noexcept
        {
            return {};
        }

        constexpr bool is_every() const noexcept
        {
            return index == every_index;
        }

        friend constexpr bool operator==(visibility_group, visibility_group) noexcept = default;
    };

    // Whether something in group `a` sees, and contacts, something in group `b`: the same group, or either in every
    // group. Symmetric.
    constexpr bool sees(const visibility_group a, const visibility_group b) noexcept
    {
        return a.is_every() || b.is_every() || a.index == b.index;
    }

    // The run's groups by name
    class visibility_groups
    {
    public:
        // The group of a name, adding it when it's new
        visibility_group add(const std::string_view name)
        {
            if (const visibility_group found = find(name); !found.is_every())
            {
                return found;
            }
            names_.emplace_back(name);
            return { static_cast<std::uint16_t>(names_.size() - 1) };
        }

        // The group of a name, or every() when the run has none of that name
        visibility_group find(const std::string_view name) const noexcept
        {
            for (std::size_t i = 0; i < names_.size(); ++i)
            {
                if (names_[i] == name)
                {
                    return { static_cast<std::uint16_t>(i) };
                }
            }
            return visibility_group::every();
        }

        // A group's name; "every" for every()
        std::string_view name(const visibility_group group) const noexcept
        {
            return group.is_every() || group.index >= names_.size() ? std::string_view{ "every" } :
                                                                      std::string_view{ names_[group.index] };
        }

        std::span<const std::string> names() const noexcept
        {
            return names_;
        }

    private:
        std::vector<std::string> names_; // by index
    };
} // namespace avis::world

#endif
