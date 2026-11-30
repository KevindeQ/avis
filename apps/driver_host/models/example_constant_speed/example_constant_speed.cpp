// example_constant_speed (docs/design/05a-driver-host.md §7): holds its heading at a constant speed on the ground, and
// sees nothing. The smallest complete model: what to copy for a new one.

#include "driver_host/model/registry.h"
#include "driver_host/model_library/kinematic_bicycle.h"

#include <memory>
#include <string_view>

namespace avis::driver_host::models::example_constant_speed
{
    namespace
    {
        constexpr std::string_view schema = R"(avis_parameters: 1
fields:
  speed: { type: number, default: 8.0, minimum: 0.0, maximum: 40.0, unit: m/s, description: "The speed it holds" }
)";

        class constant_speed final : public model::driving_model
        {
        public:
            constant_speed(model::context& context, const model::parameter_node& parameters) :
                world_{ context.world() },
                speed_{ parameters.number("speed") }
            {}

            result<void> reset(const model::vehicle_state& initial) override
            {
                initial_ = initial;
                // Straight from the start, whatever angle the wheels had
                model::vehicle_state state = initial;
                state.steering_angle = 0.0;
                bicycle_.reset(state);
                return {};
            }

            result<model::vehicle_state> advance(const model::advance_input& input) override
            {
                if (input.step_index == 0)
                {
                    return initial_;
                }
                const double seconds = static_cast<double>(input.delta_time_ns) * 1e-9;
                bicycle_.move({ .acceleration = (speed_ - bicycle_.state().speed) / seconds }, input.delta_time_ns);
                const auto ground = world_.ground(bicycle_.wheel_points());
                if (!ground)
                {
                    return std::unexpected{ ground.error() };
                }
                bicycle_.settle(*ground);
                return bicycle_.state();
            }

            result<void> observe(const model::observation&) override
            {
                return {};
            }

        private:
            model::world_services& world_;
            double speed_;
            model_library::kinematic_bicycle bicycle_{ {} };
            model::vehicle_state initial_;
        };

        std::unique_ptr<model::driving_model> create(model::context& context, const model::parameter_node& parameters)
        {
            return std::make_unique<constant_speed>(context, parameters);
        }

        constexpr model::model_info info{
            .name = "example_constant_speed",
            .version = "1.0.0",
            .description = "Holds its heading at a constant speed on the ground, and sees nothing",
            .parameters_schema = schema,
            .create = create,
        };
        AVIS_REGISTER_MODEL(info);
    } // namespace
} // namespace avis::driver_host::models::example_constant_speed
