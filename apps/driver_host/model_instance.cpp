#include "driver_host/model_instance.h"

#include "driver_host/watchdog.h"

#include "avis/log.h"

#include <format>
#include <utility>

namespace avis::driver_host
{
    namespace
    {
        constexpr std::string_view not_created = "couldn't be created";
    } // namespace

    model_instance::model_instance(
        const model::model_info& info,
        std::unique_ptr<zenoh_world_client> client,
        std::unique_ptr<model::context> context,
        watchdog* const calls) :
        info_{ &info },
        calls_{ calls },
        client_{ std::move(client) },
        context_{ std::move(context) }
    {}

    model_instance::~model_instance()
    {
        destroy();
        if (abandoned_)
        {
            static_cast<void>(context_.release());
            static_cast<void>(client_.release());
        }
    }

    template<typename Call>
    std::invoke_result_t<Call>
        model_instance::run(const std::string_view name, const std::string_view what, Call&& call)
    {
        auto outcome = [&]
        {
            const watchdog::watched_call watched{ calls_, info_->name, name };
            return run_guarded(call);
        }();
        if (!outcome)
        {
            const call_fault& fault = outcome.error();
            switch (fault.kind)
            {
            case fault_kind::failure:
                break;
            case fault_kind::exception:
                destroy();
                break;
            case fault_kind::structured:
                abandoned_ = true;
                static_cast<void>(model_.release());
                log::get("driver_host")
                    ->error("the model '{}' is abandoned after a fault in {}: {}", info_->name, name, fault.message);
                break;
            }
            return failure(what, fault.message);
        }
        if constexpr (std::is_void_v<typename std::invoke_result_t<Call>::value_type>)
        {
            return {};
        }
        else
        {
            return std::move(*outcome);
        }
    }

    template<typename Call>
    std::invoke_result_t<Call> model_instance::call_model(const std::string_view name, Call&& call)
    {
        const std::string what = std::format("failed in {}", name);
        if (!model_)
        {
            return failure(what, "its instance is gone");
        }
        return run(name, what, std::forward<Call>(call));
    }

    result<void> model_instance::create(const model::parameter_node& parameters)
    {
        auto created = run(
            "create",
            not_created,
            [&]() -> result<std::unique_ptr<model::driving_model>> { return info_->create(*context_, parameters); });
        if (!created)
        {
            return std::unexpected{ std::move(created).error() };
        }
        model_ = std::move(*created);
        if (!model_)
        {
            return failure(not_created, "it gave no instance");
        }
        return {};
    }

    result<void> model_instance::reset(const model::vehicle_state& initial)
    {
        return call_model("reset", [&] { return model_->reset(initial); });
    }

    result<model::vehicle_state> model_instance::advance(const model::advance_input& input)
    {
        return call_model("advance", [&] { return model_->advance(input); });
    }

    result<void> model_instance::observe(const model::observation& input)
    {
        return call_model("observe", [&] { return model_->observe(input); });
    }

    void model_instance::destroy()
    {
        if (!model_)
        {
            return;
        }
        const model::driving_model* const instance = model_.release(); // whatever happens, it's destroyed once
        const auto destroyed = [&]
        {
            const watchdog::watched_call watched{ calls_, info_->name, "its destructor" };
            return run_guarded(
                [&]() -> result<void>
                {
                    delete instance;
                    return {};
                });
        }();
        if (!destroyed)
        {
            abandoned_ = abandoned_ || destroyed.error().kind == fault_kind::structured;
            log::get("driver_host")
                ->error("the model '{}' failed in its destructor: {}", info_->name, destroyed.error().message);
        }
    }

    std::unexpected<error> model_instance::failure(const std::string_view what, const std::string_view why) const
    {
        return std::unexpected{ make_error(
            generic_error_kind::logic_error, std::format("the model '{}' {}: {}", info_->name, what, why)) };
    }
} // namespace avis::driver_host
