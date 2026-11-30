#ifndef AVIS_DRIVER_HOST_MODEL_INSTANCE_H
#define AVIS_DRIVER_HOST_MODEL_INSTANCE_H

// A run's model instance behind the fault firewall (docs/design/05a-driver-host.md §8), with what it works through: its
// context and the client that asks the World for it. Every call is watched by the watchdog, and after one that
//
// - returned an error, the instance stays as it is;
// - threw a C++ exception, the instance is destroyed;
// - raised a structured exception, the instance is abandoned: it's never called again, not even to be destroyed, and
//   its memory leaks with its context and client, which its threads may still use.
//
// Once it's gone, calls fail. Errors name the model and the call.
//
// Thread: the step executor's.

#include "driver_host/fault_firewall.h"
#include "driver_host/model/context.h"
#include "driver_host/model/model.h"
#include "driver_host/zenoh_world_client.h"

#include "avis/error.h"

#include <expected>
#include <memory>
#include <string_view>
#include <type_traits>

namespace avis::driver_host
{
    class watchdog;

    class model_instance
    {
    public:
        // No instance yet. `info` and the watchdog, which may be nullptr, outlive this.
        model_instance(
            const model::model_info& info,
            std::unique_ptr<zenoh_world_client> client,
            std::unique_ptr<model::context> context,
            watchdog* calls);

        // Destroys the instance, unless it's abandoned; a fault in its destructor is logged
        ~model_instance();

        model_instance(const model_instance&) = delete;
        model_instance& operator=(const model_instance&) = delete;

        result<void> create(const model::parameter_node& parameters);
        result<void> reset(const model::vehicle_state& initial);
        result<model::vehicle_state> advance(const model::advance_input& input);
        result<void> observe(const model::observation& input);

        model::context& context() noexcept
        {
            return *context_;
        }

        zenoh_world_client& client() noexcept
        {
            return *client_;
        }

    private:
        // Calls the instance there is, or fails
        template<typename Call>
        std::invoke_result_t<Call> call_model(std::string_view name, Call&& call);

        // Through the firewall, watched; `what` says in the error what failed
        template<typename Call>
        std::invoke_result_t<Call> run(std::string_view name, std::string_view what, Call&& call);

        void destroy();
        std::unexpected<error> failure(std::string_view what, std::string_view why) const;

        const model::model_info* info_;
        watchdog* calls_;
        bool abandoned_ = false;
        // The model goes before its context, and that before the client
        std::unique_ptr<zenoh_world_client> client_;
        std::unique_ptr<model::context> context_;
        std::unique_ptr<model::driving_model> model_;
    };
} // namespace avis::driver_host

#endif
