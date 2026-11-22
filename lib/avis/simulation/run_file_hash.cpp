// Hashes and changed files (docs/design/04-scenario-and-dataset.md §2.6)

#include "avis/simulation/run_file_hash.h"

#include "avis/simulation/literals.h"

#include <algorithm>
#include <format>
#include <xxhash.h>

namespace avis::simulation
{
    namespace
    {
        std::string role_of(const loaded_host& host)
        {
            return host.id.empty() ? std::string{ "host" } : host.id;
        }

        pin_status status_of(
            std::string path,
            const std::filesystem::path& file,
            const bool read,
            const std::optional<std::uint64_t>& pinned,
            const std::uint64_t actual)
        {
            pin_status status{ .path = std::move(path), .file = file, .pinned = pinned };
            if (!read)
            {
                status.state = pin_state::unread;
                return status;
            }
            status.actual = actual;
            status.state = !pinned ? pin_state::unpinned : *pinned == actual ? pin_state::matches : pin_state::changed;
            return status;
        }

        bool needs_pin(const pin_status& status) noexcept
        {
            return status.state == pin_state::changed || status.state == pin_state::unpinned;
        }

        // Calls visit(status, pin) for every pin of the run, in check_pins's order. Run is const or not, so the pins
        // are const or not.
        template<typename Run, typename Visit>
        void for_each_pin(Run& run, Visit visit)
        {
            auto& scenario_value = run.scenario_file.parsed.value;
            if (!scenario_value)
            {
                return;
            }

            if (run.world_file)
            {
                const auto& world = *run.world_file;
                visit(
                    status_of(
                        "world.hash", world.path, world.read, scenario_value->world.hash, content_hash(world.text)),
                    scenario_value->world.hash);
            }

            const std::size_t count = std::min(run.hosts.size(), scenario_value->hosts.size());
            for (std::size_t i = 0; i < count; ++i)
            {
                auto& host = run.hosts[i];
                auto& entry = scenario_value->hosts[i];
                visit(
                    status_of(
                        std::format("hosts[{}].hash", i),
                        host.setup.path,
                        host.setup.read,
                        entry.setup.hash,
                        content_hash(host.setup.text)),
                    entry.setup.hash);

                auto& setup_value = host.setup.parsed.value;
                if (!setup_value)
                {
                    continue;
                }
                const std::string role = role_of(host);
                auto& vehicle = setup_value->vehicle;
                visit(
                    status_of(
                        std::format("{}.vehicle.contact_mesh.hash", role),
                        host.contact_mesh.path,
                        host.contact_mesh.read,
                        vehicle.contact_mesh.hash,
                        content_hash(host.contact_mesh.bytes)),
                    vehicle.contact_mesh.hash);
                if (vehicle.display_model && host.display_model)
                {
                    visit(
                        status_of(
                            std::format("{}.vehicle.display_model.hash", role),
                            host.display_model->path,
                            host.display_model->read,
                            vehicle.display_model->hash,
                            content_hash(host.display_model->bytes)),
                        vehicle.display_model->hash);
                }
            }
        }
    } // namespace

    std::uint64_t content_hash(const std::span<const std::byte> bytes) noexcept
    {
        return XXH3_64bits(bytes.data(), bytes.size());
    }

    std::uint64_t content_hash(const std::string_view text) noexcept
    {
        return XXH3_64bits(text.data(), text.size());
    }

    std::string content_hash_text(const std::span<const std::byte> bytes)
    {
        return format_hash(content_hash(bytes));
    }

    std::string content_hash_text(const std::string_view text)
    {
        return format_hash(content_hash(text));
    }

    std::string_view to_string(const pin_state state) noexcept
    {
        switch (state)
        {
        case pin_state::matches:
            return "matches";
        case pin_state::changed:
            return "changed";
        case pin_state::unpinned:
            return "unpinned";
        case pin_state::unread:
            return "unread";
        }
        return "unknown";
    }

    std::vector<pin_status> check_pins(const run_files& run)
    {
        std::vector<pin_status> pins;
        for_each_pin(
            run, [&](pin_status status, const std::optional<std::uint64_t>&) { pins.push_back(std::move(status)); });
        return pins;
    }

    bool has_changed_pins(const std::span<const pin_status> pins) noexcept
    {
        return std::ranges::any_of(pins, [](const pin_status& p) { return p.state == pin_state::changed; });
    }

    std::size_t accept_changes(run_files& run)
    {
        std::size_t accepted = 0;
        for_each_pin(
            run,
            [&](const pin_status& status, std::optional<std::uint64_t>& pin)
            {
                if (needs_pin(status))
                {
                    pin = status.actual;
                    ++accepted;
                }
            });
        return accepted;
    }
} // namespace avis::simulation
