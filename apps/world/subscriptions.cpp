#include "world/subscriptions.h"

#include "avis/network/key_expressions.h"
#include "avis/simulation/random.h"
#include "avis/simulation/run_files_protocol.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <set>
#include <string_view>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol;
        namespace wh = network::protocol::world_host;

        std::string_view kind_name(const wh::sensor_kind kind) noexcept
        {
            switch (kind)
            {
            case wh::sensor_kind::camera:
                return "camera";
            case wh::sensor_kind::lidar:
                return "lidar";
            case wh::sensor_kind::gnss_imu:
                return "gnss_imu";
            }
            return "?";
        }

        std::string_view content_name(const wh::world_content content) noexcept
        {
            switch (content)
            {
            case wh::world_content::mesh:
                return "mesh";
            case wh::world_content::textures:
                return "textures";
            case wh::world_content::semantics:
                return "semantics";
            case wh::world_content::reflectivity:
                return "reflectivity";
            case wh::world_content::actors:
                return "actors";
            }
            return "?";
        }

        // Every world asset pack has a mesh; the rest are its capabilities (04a §6.2)
        bool world_has(const world_asset::manifest& world, const wh::world_content content) noexcept
        {
            using world_asset::pack_capability;
            switch (content)
            {
            case wh::world_content::mesh:
                return true;
            case wh::world_content::textures:
                return world.has(pack_capability::textures);
            case wh::world_content::semantics:
                return world.has(pack_capability::semantics);
            case wh::world_content::reflectivity:
                return world.has(pack_capability::reflectivity);
            case wh::world_content::actors:
                return world.has(pack_capability::recorded_actors) || world.has(pack_capability::stationary_actors);
            }
            return false;
        }

        protocol::diagnostic make_diagnostic(const protocol::severity severity, std::string path, std::string message)
        {
            return { .severity = severity, .path = std::move(path), .message = std::move(message) };
        }

        std::string indented(const std::string_view yaml)
        {
            std::string text;
            std::size_t at = 0;
            while (at < yaml.size())
            {
                std::size_t end = yaml.find('\n', at);
                if (end == std::string_view::npos)
                {
                    end = yaml.size();
                }
                const std::string_view line = yaml.substr(at, end - at);
                if (!line.empty())
                {
                    text += "  ";
                    text += line;
                }
                text += '\n';
                at = end + 1;
            }
            return text;
        }
    } // namespace

    std::string effective_parameters_text(const sensors::capture_schedule& schedule, const std::string_view parameters)
    {
        std::string text = std::format("rate_hz: {}\nphase_ns: {}\n", schedule.rate_hz(), schedule.phase_ns());
        const bool none = parameters.find_first_not_of(" \t\r\n") == std::string_view::npos;
        if (none)
        {
            text += "parameters: {}\n";
        }
        else
        {
            text += "parameters:\n";
            text += indented(parameters);
        }
        return text;
    }

    subscription_outcome subscribe_sensors(const wh::subscribe_request& request, const subscription_context& context)
    {
        subscription_outcome outcome;
        std::vector<protocol::diagnostic> errors;
        std::set<std::string_view> names;

        for (std::size_t index = 0; index < request.sensors.size(); ++index)
        {
            const wh::sensor_subscription& subscription = request.sensors[index];
            const std::string path = std::format("{}.sensors[{}]", context.host_id, index);
            const std::size_t errors_before = errors.size();
            const auto error = [&](const std::string_view field, std::string message)
            {
                errors.push_back(make_diagnostic(
                    protocol::severity::error,
                    field.empty() ? path : std::format("{}.{}", path, field),
                    std::move(message)));
            };

            run_sensor sensor{
                .name = subscription.name,
                .sensor_id = static_cast<std::uint32_t>(index),
                .kind = subscription.kind,
                .model = subscription.model,
                .pose_binding = subscription.pose_binding,
                .mount = subscription.mount,
                .kind_parameters = subscription.kind_parameters,
            };
            std::vector<protocol::diagnostic> warnings;

            if (subscription.name.empty())
            {
                error("name", "a sensor needs a name");
            }
            else if (!names.insert(subscription.name).second)
            {
                error("name", std::format("'{}' names another sensor of the host too", subscription.name));
            }

            // The mount: finite, with a unit orientation
            const Eigen::Quaternionf& orientation = subscription.mount.orientation;
            if (!subscription.mount.position.allFinite() || !orientation.coeffs().allFinite() ||
                std::abs(orientation.squaredNorm() - 1.0f) > 1e-3f)
            {
                error("mount", "must be a finite position with a unit quaternion");
            }

            if (const auto* camera = std::get_if<wh::camera_kind_parameters>(&subscription.kind_parameters))
            {
                if (!std::isfinite(camera->max_distance) || camera->max_distance <= 0.0f)
                {
                    error("kind_parameters.max_distance", "must be a positive distance");
                }
            }

            const sensors::sensor_model_registry::entry* model = context.registry->find(subscription.model);
            if (model == nullptr)
            {
                error(
                    "model",
                    std::format(
                        "'{}' isn't a sensor model of this World{}",
                        subscription.model,
                        context.registry->empty() ? " (it has none)" : ""));
                continue;
            }
            const wh::sensor_model_info& info = model->descriptor.info;
            if (info.kind != subscription.kind)
            {
                error(
                    "kind",
                    std::format(
                        "'{}' is a {} model, not a {} one",
                        info.name,
                        kind_name(info.kind),
                        kind_name(subscription.kind)));
            }
            if (std::ranges::find(info.pose_bindings, subscription.pose_binding) == info.pose_bindings.end())
            {
                error(
                    "pose_binding",
                    std::format(
                        "'{}' doesn't serve the {} binding",
                        info.name,
                        subscription.pose_binding == wh::pose_binding::vehicle ? "vehicle" : "world"));
            }
            for (const wh::world_content content : info.world_content)
            {
                if (!world_has(*context.world, content))
                {
                    error(
                        "model",
                        std::format(
                            "'{}' needs the world's {}, which '{}' doesn't have",
                            info.name,
                            content_name(content),
                            context.world->world_id));
                }
            }

            // The rate: the subscription's, or the model's default
            const double rate = subscription.rate_hz ? static_cast<double>(*subscription.rate_hz) :
                                                       static_cast<double>(info.default_rate_hz);
            if (!std::isfinite(rate) || rate <= 0.0)
            {
                error(
                    "rate_hz",
                    subscription.rate_hz ? std::string{ "must be a positive rate" } :
                                           std::format("'{}' has no default rate: give one", info.name));
            }

            // The parameters against the model's schema (15.7)
            const simulation::parameter_validation validation =
                simulation::validate_parameters(model->schema, subscription.parameters, path + ".parameters");
            for (const simulation::diagnostic& d : validation.diagnostics)
            {
                protocol::diagnostic converted = simulation::to_protocol(d);
                (converted.severity == protocol::severity::error ? errors : warnings).push_back(std::move(converted));
            }

            if (errors.size() != errors_before)
            {
                continue;
            }

            sensor.schedule = sensors::capture_schedule{ rate, subscription.phase_ns, context.step_ns };
            if (sensor.schedule.clamped())
            {
                warnings.push_back(make_diagnostic(
                    protocol::severity::warning,
                    path + ".rate_hz",
                    std::format(
                        "{} Hz is above the step rate: clamped to {} Hz, one capture per step",
                        rate,
                        sensor.schedule.rate_hz())));
            }
            sensor.parameters = validation.effective_yaml;
            std::optional<wh::camera_calibration> calibration;
            if (const auto* camera = std::get_if<wh::camera_kind_parameters>(&sensor.kind_parameters))
            {
                calibration = camera->calibration;
            }
            if (model->descriptor.resolve)
            {
                // What the model can't honour it reports (02a §4.3)
                sensors::effective_sensor effective =
                    model->descriptor.resolve(sensor.kind_parameters, sensor.parameters, *context.world);
                if (!effective.errors.empty())
                {
                    for (std::string& why : effective.errors)
                    {
                        error("", std::move(why));
                    }
                    continue;
                }
                sensor.parameters = std::move(effective.parameters);
                calibration = std::move(effective.calibration);
                for (std::string& warning : effective.warnings)
                {
                    warnings.push_back(make_diagnostic(protocol::severity::warning, path, std::move(warning)));
                }
            }
            sensor.calibration = calibration;
            sensor.effective_parameters = effective_parameters_text(sensor.schedule, sensor.parameters);
            sensor.seed = simulation::sensor_seed(context.host_seed, sensor.name);
            if (const auto* camera = std::get_if<wh::camera_kind_parameters>(&sensor.kind_parameters))
            {
                sensor.radius_m = camera->max_distance;
            }
            else if (model->descriptor.tile_radius)
            {
                sensor.radius_m = model->descriptor.tile_radius(sensor.parameters);
            }

            auto key = network::keys::sensor(context.session_id, context.world_id, context.host_id, sensor.sensor_id);
            if (!key)
            {
                error("", std::format("no sensor key: {}", key.error().message));
                continue;
            }
            sensor.key = std::move(*key);

            wh::subscribed_sensor subscribed{ .name = sensor.name,
                                              .sensor_id = sensor.sensor_id,
                                              .key = sensor.key,
                                              .effective_parameters = sensor.effective_parameters,
                                              .diagnostics = std::move(warnings) };
            subscribed.calibration = std::move(calibration);
            outcome.reply.sensors.push_back(std::move(subscribed));
            outcome.sensors.push_back(std::move(sensor));
        }

        if (!errors.empty())
        {
            outcome.reply =
                wh::subscribe_reply{ .status = wh::subscribe_status::refused, .diagnostics = std::move(errors) };
            outcome.sensors.clear();
        }
        return outcome;
    }
} // namespace avis::world
