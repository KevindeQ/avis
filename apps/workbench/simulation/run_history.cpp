#include "simulation/run_history.h"

#include <algorithm>
#include <format>
#include <iterator>
#include <type_traits>

namespace avis::workbench::simulation
{
    namespace
    {
        std::string property_key(const network::protocol::entity_id entity, const std::string_view key)
        {
            return std::format("{}/{}", entity, key);
        }
    } // namespace

    std::string
        signal_name(const std::string_view source, const std::string_view entity_name, const std::string_view key)
    {
        return entity_name.empty() ? std::format("{}/{}", source, key) :
                                     std::format("{}/{}/{}", source, entity_name, key);
    }

    std::string timing_signal_name(const std::string_view process, const std::string_view phase)
    {
        return std::format("timing.{}.{}", process.empty() ? std::string_view{ "world" } : process, phase);
    }

    run_history::run_history(const std::size_t signal_limit) : signal_limit_{ std::max<std::size_t>(signal_limit, 4) }
    {}

    void run_history::clear(const avis::simulation::simulation_duration delta_time)
    {
        delta_time_ = delta_time;
        last_step_.reset();
        signals_.clear();
        by_name_.clear();
        by_property_.clear();
        markers_.clear();
    }

    void run_history::append(const history_step& step)
    {
        last_step_ = last_step_ ? std::max(*last_step_, step.step) : step.step;
        for (const history_sample& sample : step.samples)
        {
            add(sample, step.step);
        }
        for (const history_marker& marker : step.markers)
        {
            add_marker(marker);
        }
    }

    void run_history::add_marker(history_marker marker)
    {
        // After every marker of its step or before it: the order they came in, within a step
        const auto at = std::upper_bound(
            markers_.begin(),
            markers_.end(),
            marker.marker.step,
            [](const avis::simulation::step_index step, const history_marker& other)
            { return step < other.marker.step; });
        markers_.insert(at, std::move(marker));
    }

    const run_history::signal* run_history::find(const std::string_view name) const
    {
        const auto found = by_name_.find(std::string{ name });
        return found != by_name_.end() ? &signals_[found->second] : nullptr;
    }

    const run_history::signal*
        run_history::find_property(const network::protocol::entity_id entity, const std::string_view key) const
    {
        const auto found = by_property_.find(property_key(entity, key));
        return found != by_property_.end() ? &signals_[found->second] : nullptr;
    }

    std::optional<std::pair<avis::simulation::step_index, double>>
        run_history::value_at(const signal& signal, const avis::simulation::step_index step) const
    {
        const auto after = std::upper_bound(signal.steps.begin(), signal.steps.end(), step);
        if (after == signal.steps.begin())
        {
            return std::nullopt;
        }
        const auto index = static_cast<std::size_t>(std::distance(signal.steps.begin(), after) - 1);
        return std::pair{ signal.steps[index], signal.values[index] };
    }

    std::span<const history_marker> run_history::markers_at(const avis::simulation::step_index step) const
    {
        const auto [first, last] = std::equal_range(
            markers_.begin(),
            markers_.end(),
            step,
            [](const auto& left, const auto& right)
            {
                const auto step_of = []<typename T>(const T& value)
                {
                    if constexpr (std::is_same_v<T, history_marker>)
                    {
                        return value.marker.step;
                    }
                    else
                    {
                        return value;
                    }
                };
                return step_of(left) < step_of(right);
            });
        return { first, last };
    }

    void run_history::add(const history_sample& sample, const avis::simulation::step_index step)
    {
        auto [found, added] = by_name_.try_emplace(sample.signal, signals_.size());
        if (added)
        {
            signals_.push_back({ .name = sample.signal });
        }
        signal& target = signals_[found->second];
        if (!sample.unit.empty())
        {
            target.unit = sample.unit;
        }
        if (sample.entity != network::protocol::no_entity && !sample.key.empty())
        {
            by_property_.insert_or_assign(property_key(sample.entity, sample.key), found->second);
        }

        // A value for a step it has replaces it; steps only go forward within a run
        if (!target.steps.empty() && target.steps.back() >= step)
        {
            if (target.steps.back() == step)
            {
                target.values.back() = sample.value;
            }
            return;
        }
        if (target.values.size() >= signal_limit_)
        {
            decimate(target);
        }
        target.steps.push_back(step);
        target.values.push_back(sample.value);
    }

    void run_history::decimate(signal& signal) const
    {
        // The oldest half keeps every other value: 0, 2, 4, …
        const std::size_t half = signal.values.size() / 2;
        std::size_t kept = 0;
        for (std::size_t index = 0; index < half; index += 2)
        {
            signal.steps[kept] = signal.steps[index];
            signal.values[kept] = signal.values[index];
            ++kept;
        }
        const auto erase_from = static_cast<std::ptrdiff_t>(kept);
        const auto erase_to = static_cast<std::ptrdiff_t>(half);
        signal.steps.erase(signal.steps.begin() + erase_from, signal.steps.begin() + erase_to);
        signal.values.erase(signal.values.begin() + erase_from, signal.values.begin() + erase_to);
        ++signal.decimations;
    }
} // namespace avis::workbench::simulation
