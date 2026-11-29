#include "world/requests/request_journal.h"

#include <format>

namespace avis::world
{
    namespace protocol = network::protocol;
    namespace wh = network::protocol::world_host;

    void request_journal::reset(const loaded_run* const run)
    {
        const std::scoped_lock lock{ mutex_ };
        run_ = run;
        step_.reset();
        uses_.clear();
        objects_.clear();
    }

    void request_journal::begin_step(const std::uint64_t step)
    {
        const std::scoped_lock lock{ mutex_ };
        step_ = step;
        objects_.clear();
    }

    step_requests request_journal::end_step()
    {
        const std::scoped_lock lock{ mutex_ };
        step_requests taken;
        for (auto& [key, event] : uses_)
        {
            taken.events.push_back(std::move(event));
        }
        for (auto& [key, record] : objects_)
        {
            taken.objects.push_back(std::move(record));
        }
        uses_.clear();
        objects_.clear();
        step_.reset();
        return taken;
    }

    std::optional<std::uint64_t> request_journal::step_in_progress(const loaded_run* const run) const
    {
        const std::scoped_lock lock{ mutex_ };
        return run == run_ ? step_ : std::nullopt;
    }

    void request_journal::use(
        const loaded_run* const run,
        const std::size_t host_index,
        const std::string_view host_id,
        const protocol::entity_id vehicle,
        const std::string_view request)
    {
        const std::scoped_lock lock{ mutex_ };
        if (run != run_)
        {
            return;
        }
        uses_.try_emplace(
            std::pair{ host_index, std::string{ request } },
            protocol::timeline_event_entry{ .kind = protocol::timeline_event_kind::privileged_use,
                                            .host_id = std::string{ host_id },
                                            .entity = vehicle,
                                            .other = protocol::no_entity,
                                            .name = std::string{ request },
                                            .message = std::format("{} used {}", host_id, request) });
    }

    bool request_journal::record(
        const loaded_run* const run, const std::size_t host_index, wh::ideal_objects_record record)
    {
        const std::scoped_lock lock{ mutex_ };
        if (run != run_ || step_ != record.request.prefix.step_index)
        {
            return false;
        }
        const std::pair key{ host_index, record.request.prefix.request_index };
        objects_.emplace(key, std::move(record));
        return true;
    }
} // namespace avis::world
