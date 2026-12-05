#include "ui/process_panels.h"

#include "simulation/connection_thread.h"
#include "ui/layer_model.h"

#include "avis/network/protocol/world_host/sensors.h"

#include <QVariantMap>
#include <yaml-cpp/yaml.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <ranges>

namespace avis::workbench::ui
{
    namespace
    {
        constexpr std::chrono::milliseconds refresh_interval{ 250 }; // at most 4 rebuilds a second

        QString text(const std::string_view value)
        {
            return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
        }

        panel_row row(const std::string_view label, const std::string_view value, const bool marked = false)
        {
            return { .label = text(label), .value = text(value), .marked = marked };
        }

        std::string version(const std::uint16_t major, const std::uint16_t minor)
        {
            return std::format("{}.{}", major, minor);
        }

        std::string debug_mode(const network::protocol::debug_mode_info& mode)
        {
            return mode.enabled ? std::format("on (lease {} ms)", mode.lease_ms) : std::string{ "off" };
        }

        std::string number(const double value)
        {
            if (value == static_cast<double>(static_cast<long long>(value)) && std::abs(value) < 1e15)
            {
                return std::format("{}", static_cast<long long>(value));
            }
            return std::format("{:.3f}", value);
        }

        // A YAML block's scalars as rows by dotted path; sequences of scalars in flow style
        void flatten(const YAML::Node& node, const std::string& prefix, std::vector<panel_row>& rows)
        {
            if (node.IsMap())
            {
                for (const auto& entry : node)
                {
                    const std::string key = entry.first.as<std::string>();
                    flatten(entry.second, prefix.empty() ? key : prefix + "." + key, rows);
                }
                return;
            }
            if (node.IsSequence())
            {
                YAML::Emitter emitter;
                emitter << YAML::Flow << node;
                rows.push_back(row(prefix, emitter.c_str()));
                return;
            }
            rows.push_back(row(prefix, node.IsScalar() ? node.Scalar() : std::string{}));
        }

        std::vector<panel_row> parameter_rows(const std::string_view block)
        {
            std::vector<panel_row> rows;
            if (block.empty())
            {
                return rows;
            }
            try
            {
                flatten(YAML::Load(std::string{ block }), {}, rows);
            }
            catch (const YAML::Exception&)
            {
                rows.push_back(row("parameters", block));
            }
            return rows;
        }

        std::string kind_name(const network::protocol::world_host::sensor_kind kind)
        {
            switch (kind)
            {
            case network::protocol::world_host::sensor_kind::camera:
                return "camera";
            case network::protocol::world_host::sensor_kind::lidar:
                return "lidar";
            case network::protocol::world_host::sensor_kind::gnss_imu:
                return "gnss_imu";
            }
            return "sensor";
        }

        std::string gpu_features(const network::protocol::world::gpu_features features)
        {
            using network::protocol::world::gpu_features;
            const auto has = [features](const gpu_features feature)
            { return (static_cast<std::uint8_t>(features) & static_cast<std::uint8_t>(feature)) != 0; };
            std::string out;
            const auto add = [&out](const std::string_view name)
            {
                out += out.empty() ? "" : ", ";
                out += name;
            };
            if (has(gpu_features::shader_model_6_6))
            {
                add("SM 6.6");
            }
            if (has(gpu_features::bindless_tier_3))
            {
                add("bindless tier 3");
            }
            if (has(gpu_features::enhanced_barriers))
            {
                add("enhanced barriers");
            }
            if (has(gpu_features::raytracing_1_1))
            {
                add("DXR 1.1");
            }
            return out.empty() ? std::string{ "none" } : out;
        }

        // The telemetry's counters: tiles and prefetch first, as the World panel leads with them
        panel_section telemetry_section(const network::protocol::telemetry& telemetry)
        {
            std::vector<const network::protocol::telemetry_counter*> counters;
            counters.reserve(telemetry.counters.size());
            for (const network::protocol::telemetry_counter& counter : telemetry.counters)
            {
                counters.push_back(&counter);
            }
            const auto rank = [](const std::string& name)
            { return name.starts_with("tiles.") ? 0 : (name.starts_with("prefetch.") ? 1 : 2); };
            std::ranges::stable_sort(
                counters,
                [&rank](const auto* left, const auto* right) { return rank(left->name) < rank(right->name); });
            panel_section section{ .title = QStringLiteral("Telemetry") };
            for (const network::protocol::telemetry_counter* counter : counters)
            {
                section.rows.push_back(row(counter->name, number(counter->value)));
            }
            return section;
        }
    } // namespace

    QVariantList to_variant(const std::vector<panel_section>& sections)
    {
        QVariantList out;
        out.reserve(static_cast<qsizetype>(sections.size()));
        for (const panel_section& section : sections)
        {
            QVariantList rows;
            rows.reserve(static_cast<qsizetype>(section.rows.size()));
            for (const panel_row& entry : section.rows)
            {
                rows.push_back(
                    QVariantMap{ { QStringLiteral("label"), entry.label },
                                 { QStringLiteral("value"), entry.value },
                                 { QStringLiteral("marked"), entry.marked },
                                 { QStringLiteral("sensor"), entry.sensor },
                                 { QStringLiteral("shown"), entry.shown } });
            }
            out.push_back(QVariantMap{ { QStringLiteral("title"), section.title }, { QStringLiteral("rows"), rows } });
        }
        return out;
    }

    // ---- host_layer_filter

    host_layer_filter::host_layer_filter(QString host, QObject* parent) :
        QSortFilterProxyModel{ parent },
        host_{ std::move(host) }
    {}

    void host_layer_filter::setChecked(const int row, const bool on)
    {
        const QModelIndex source = mapToSource(index(row, 0));
        if (source.isValid())
        {
            QMetaObject::invokeMethod(sourceModel(), "setChecked", Q_ARG(int, source.row()), Q_ARG(bool, on));
        }
    }

    bool host_layer_filter::filterAcceptsRow(const int source_row, const QModelIndex& source_parent) const
    {
        const QModelIndex index = sourceModel()->index(source_row, 0, source_parent);
        // The host's row is the panel itself
        return index.data(layer_model::host_role).toString() == host_ &&
               index.data(layer_model::kind_role).toString() != QStringLiteral("host");
    }

    // ---- world_panel_model

    void world_panel_model::set(const bool bound, QString title, std::vector<panel_section> sections)
    {
        bound_ = bound;
        title_ = std::move(title);
        sections_ = std::move(sections);
        Q_EMIT changed();
    }

    // ---- host_panels_model

    void host_panels_model::set(std::vector<panel> panels, QAbstractItemModel* layers)
    {
        const bool same_hosts = std::ranges::equal(panels, panels_, {}, &panel::host, &panel::host);
        if (same_hosts)
        {
            for (std::size_t index = 0; index < panels.size(); ++index)
            {
                panels_[index].bound = panels[index].bound;
                panels_[index].sections = std::move(panels[index].sections);
            }
            if (!panels_.empty())
            {
                Q_EMIT dataChanged(this->index(0), this->index(count() - 1), { bound_role, sections_role });
            }
            return;
        }

        beginResetModel();
        for (panel& entry : panels)
        {
            const auto kept = std::ranges::find(panels_, entry.host, &panel::host);
            if (kept != panels_.end() && kept->layers)
            {
                entry.layers = std::move(kept->layers);
            }
            else
            {
                entry.layers = std::make_unique<host_layer_filter>(entry.host);
                entry.layers->setSourceModel(layers);
            }
        }
        panels_ = std::move(panels);
        endResetModel();
        Q_EMIT count_changed();
    }

    int host_panels_model::rowCount(const QModelIndex& parent) const
    {
        return parent.isValid() ? 0 : count();
    }

    QVariant host_panels_model::data(const QModelIndex& index, const int role) const
    {
        if (!checkIndex(index, CheckIndexOption::IndexIsValid | CheckIndexOption::ParentIsInvalid))
        {
            return {};
        }
        const panel& entry = panels_[static_cast<std::size_t>(index.row())];
        switch (role)
        {
        case Qt::DisplayRole:
        case host_role:
            return entry.host;
        case bound_role:
            return entry.bound;
        case sections_role:
            return to_variant(entry.sections);
        case layers_role:
            return QVariant::fromValue(static_cast<QObject*>(entry.layers.get()));
        default:
            return {};
        }
    }

    QHash<int, QByteArray> host_panels_model::roleNames() const
    {
        return {
            { host_role, "host" }, { bound_role, "bound" }, { sections_role, "sections" }, { layers_role, "layers" }
        };
    }

    // ---- process_panels

    process_panels::process_panels(
        const simulation::run_history& history, QAbstractItemModel& layers, post_function post, QObject* parent) :
        QObject{ parent },
        history_{ history },
        layers_{ layers },
        post_{ std::move(post) }
    {
        refresh_.setSingleShot(true);
        refresh_.setInterval(refresh_interval);
        connect(&refresh_, &QTimer::timeout, this, &process_panels::rebuild);
        rebuild();
    }

    network::protocol::pose capture_pose(const Eigen::Affine3f& world_from_view)
    {
        // The view looks down its -z
        const Eigen::Vector3f forward = world_from_view.linear() * -Eigen::Vector3f::UnitZ();
        const float yaw = std::hypot(forward.x(), forward.y()) > 1e-6f ? std::atan2(forward.y(), forward.x()) : 0.0f;
        return { .position = world_from_view.translation().cast<double>(),
                 .orientation = Eigen::Quaternionf{ Eigen::AngleAxisf{ yaw, Eigen::Vector3f::UnitZ() } } };
    }

    std::string sensor_model_parameters(const std::string& effective_parameters)
    {
        if (effective_parameters.empty())
        {
            return {};
        }
        try
        {
            const YAML::Node node = YAML::Load(effective_parameters);
            if (node.IsMap() && node["parameters"])
            {
                YAML::Emitter out;
                out << node["parameters"];
                return out.c_str();
            }
        }
        catch (const YAML::Exception&)
        {}
        return effective_parameters;
    }

    void process_panels::set_connections(const simulation::connection_state& state)
    {
        world_binding_ = state.world;
        host_bindings_ = state.hosts;
        Q_EMIT sensors_changed();
        if (!state.scenario_hosts.empty() || scenario_hosts_.empty())
        {
            scenario_hosts_ = state.scenario_hosts;
        }
        rebuild();
    }

    void process_panels::set_run(const avis::simulation::run_files& run)
    {
        scenario_hosts_.clear();
        setups_.clear();
        for (const avis::simulation::loaded_host& host : run.hosts)
        {
            scenario_hosts_.push_back(host.id);
            setups_.push_back(host.setup.parsed.value);
        }
        rebuild();
    }

    void process_panels::set_run_details(simulation::run_details details)
    {
        details_ = std::move(details);
        // The observer is the run's: the lidars shown before go to the new one
        for (const auto& [host, sensor] : shown_)
        {
            post_(simulation::set_lidar_shown{ .host = host, .sensor = sensor, .shown = true });
        }
        Q_EMIT sensors_changed();
        rebuild();
    }

    QStringList process_panels::lidar_models() const
    {
        QStringList models;
        if (world_binding_)
        {
            for (const network::protocol::world_host::sensor_model_info& model :
                 world_binding_->description.sensor_models)
            {
                if (model.kind == network::protocol::world_host::sensor_kind::lidar)
                {
                    models.push_back(text(model.name));
                }
            }
        }
        return models;
    }

    QVariantList process_panels::checkable_lidars() const
    {
        QVariantList lidars;
        for (std::size_t i = 0; i < details_.host_ids.size() && i < details_.hosts.size(); ++i)
        {
            if (!details_.hosts[i])
            {
                continue;
            }
            for (const network::protocol::host::loaded_sensor& sensor : details_.hosts[i]->sensors)
            {
                if (sensor.kind == network::protocol::world_host::sensor_kind::lidar)
                {
                    lidars.push_back(
                        QVariantMap{
                            { QStringLiteral("host"), text(details_.host_ids[i]) },
                            { QStringLiteral("sensor"), text(sensor.name) },
                            { QStringLiteral("label"),
                              text(std::format("{} / {} ({})", details_.host_ids[i], sensor.name, sensor.model)) } });
                }
            }
        }
        return lidars;
    }

    QString process_panels::checked_lidar() const
    {
        return checked_ ? text(checked_->first + "/" + checked_->second) : QString{};
    }

    void process_panels::captureLidar(const QString& model)
    {
        const std::optional<network::protocol::pose> pose = camera_pose_ ? camera_pose_() : std::nullopt;
        if (!pose)
        {
            return;
        }
        post_(simulation::capture_lidar{ .model = model.toStdString(), .pose = *pose });
    }

    void process_panels::checkSensor(const QString& host, const QString& sensor)
    {
        if (host.isEmpty())
        {
            checked_.reset();
            post_(simulation::set_sensor_check{});
            Q_EMIT sensors_changed();
            return;
        }
        const std::string host_id = host.toStdString();
        const std::string name = sensor.toStdString();
        const auto found = std::ranges::find(details_.host_ids, host_id);
        const auto index = static_cast<std::size_t>(std::distance(details_.host_ids.begin(), found));
        if (found == details_.host_ids.end() || index >= details_.hosts.size() || !details_.hosts[index])
        {
            return;
        }
        const auto& sensors = details_.hosts[index]->sensors;
        const auto loaded = std::ranges::find(sensors, name, &network::protocol::host::loaded_sensor::name);
        if (loaded == sensors.end() || loaded->kind != network::protocol::world_host::sensor_kind::lidar)
        {
            return;
        }
        checked_ = { host_id, name };
        post_(
            simulation::set_sensor_check{ .host = host_id,
                                          .sensor = name,
                                          .model = loaded->model,
                                          .parameters = sensor_model_parameters(loaded->effective_parameters) });
        Q_EMIT sensors_changed();
    }

    void process_panels::add_telemetry(const std::vector<simulation::remote_telemetry>& telemetry)
    {
        for (const simulation::remote_telemetry& sample : telemetry)
        {
            telemetry_[sample.source] = sample.telemetry;
        }
        step_appended();
    }

    void process_panels::step_appended()
    {
        if (!refresh_.isActive())
        {
            refresh_.start();
        }
    }

    void process_panels::run_started()
    {
        telemetry_.clear();
        details_ = {};
        Q_EMIT sensors_changed();
        rebuild();
    }

    void process_panels::setLidarShown(const QString& host, const QString& sensor, const bool shown)
    {
        const std::pair key{ host.toStdString(), sensor.toStdString() };
        if (shown)
        {
            shown_.insert(key);
        }
        else
        {
            shown_.erase(key);
        }
        post_(simulation::set_lidar_shown{ .host = key.first, .sensor = key.second, .shown = shown });
        rebuild();
    }

    void process_panels::rebuild()
    {
        world_.set(
            world_binding_.has_value(),
            world_binding_ ? QStringLiteral("World — %1").arg(text(world_binding_->description.world_id)) :
                             QStringLiteral("World"),
            build_world());

        std::vector<host_panels_model::panel> panels;
        panels.reserve(scenario_hosts_.size());
        for (std::size_t index = 0; index < scenario_hosts_.size(); ++index)
        {
            const std::string& id = scenario_hosts_[index];
            panels.push_back(
                { .host = text(id),
                  .bound = std::ranges::find(host_bindings_, id, &simulation::bound_host::slot) != host_bindings_.end(),
                  .sections = build_host(index, id) });
        }
        hosts_.set(std::move(panels), &layers_);
    }

    panel_section process_panels::timings_of(const std::string& process) const
    {
        panel_section section{ .title = QStringLiteral("Last step (ms)") };
        const std::optional<avis::simulation::step_index> last = history_.last_step();
        if (!last)
        {
            return section;
        }
        const std::string prefix = std::format("timing.{}.", process);
        double total = 0.0;
        for (const simulation::run_history::signal& signal : history_.signals())
        {
            if (!signal.name.starts_with(prefix) || signal.steps.empty() || signal.steps.back() != *last)
            {
                continue;
            }
            total += signal.values.back();
            section.rows.push_back(row(
                std::string_view{ signal.name }.substr(prefix.size()), std::format("{:.2f}", signal.values.back())));
        }
        if (!section.rows.empty())
        {
            section.rows.push_back(row("total", std::format("{:.2f}", total)));
        }
        section.title = QStringLiteral("Step %1 timings (ms)").arg(*last);
        return section;
    }

    std::vector<panel_section> process_panels::build_world() const
    {
        std::vector<panel_section> sections;
        if (!world_binding_)
        {
            sections.push_back({ .title = QStringLiteral("Connection"), .rows = { row("state", "not bound") } });
            return sections;
        }
        const network::protocol::world::describe_reply& world = world_binding_->description;

        sections.push_back(
            { .title = QStringLiteral("Connection"),
              .rows = { row("world_id", world.world_id),
                        row("version", world.world_version),
                        row("host", world.host_name),
                        row("zenoh id", world_binding_->zenoh_id),
                        row("protocol", version(world.protocol_major, world.protocol_minor)),
                        row("world-host API", version(world.world_host_api_major, world.world_host_api_minor)),
                        row("debug mode", debug_mode(world.debug_mode)) } });

        panel_section catalogue{ .title = QStringLiteral("Worlds") };
        for (const network::protocol::world::world_entry& entry : world.worlds)
        {
            catalogue.rows.push_back(
                row(entry.world_id,
                    std::format("{} · {} routes, {} spawns", entry.name, entry.routes.size(), entry.spawns.size())));
        }
        sections.push_back(std::move(catalogue));

        sections.push_back(
            { .title = QStringLiteral("GPU"),
              .rows = { row("adapter", world.gpu.adapter_name),
                        row("features", gpu_features(world.gpu.features), !world.gpu.supported()) } });

        if (details_.world)
        {
            const network::protocol::run_frame& frame = details_.world->run_frame;
            sections.push_back(
                { .title = QStringLiteral("Run frame"),
                  .rows = { row("anchor cell", std::format("{:#018x}", frame.anchor_cell)),
                            row("origin (WGS84)",
                                std::format(
                                    "{:.7f}°, {:.7f}°, {:.2f} m",
                                    frame.origin_wgs84.x(),
                                    frame.origin_wgs84.y(),
                                    frame.origin_wgs84.z())),
                            row("epoch", std::format("{:.2f}", frame.epoch)),
                            row("steps",
                                details_.world->step_count == 0 ?
                                    std::string{ "open-ended" } :
                                    number(static_cast<double>(details_.world->step_count))) } });
        }

        if (const auto found = telemetry_.find("world"); found != telemetry_.end())
        {
            sections.push_back(telemetry_section(found->second));
        }
        if (panel_section timings = timings_of("world"); !timings.rows.empty())
        {
            sections.push_back(std::move(timings));
        }

        // The scene stream: the last step's messages per source, and the average over the history's last 100 steps
        panel_section stream{ .title = QStringLiteral("Scene stream (messages per step)") };
        const std::optional<avis::simulation::step_index> last = history_.last_step();
        for (const simulation::run_history::signal& signal : history_.signals())
        {
            if (!signal.name.starts_with("stream.") || signal.values.empty())
            {
                continue;
            }
            const std::size_t count = std::min<std::size_t>(signal.values.size(), 100);
            double sum = 0.0;
            for (std::size_t index = signal.values.size() - count; index < signal.values.size(); ++index)
            {
                sum += signal.values[index];
            }
            const std::string_view source = std::string_view{ signal.name }.substr(
                7, signal.name.size() - 7 - std::string_view{ ".messages" }.size());
            const double latest = last && signal.steps.back() == *last ? signal.values.back() : 0.0;
            stream.rows.push_back(
                row(source, std::format("{} (avg {:.1f})", number(latest), sum / static_cast<double>(count))));
        }
        if (!stream.rows.empty())
        {
            sections.push_back(std::move(stream));
        }
        return sections;
    }

    std::vector<panel_section> process_panels::build_host(const std::size_t index, const std::string& id) const
    {
        std::vector<panel_section> sections;
        const auto binding = std::ranges::find(host_bindings_, id, &simulation::bound_host::slot);
        if (binding == host_bindings_.end())
        {
            sections.push_back({ .title = QStringLiteral("Connection"), .rows = { row("state", "not bound") } });
        }
        else
        {
            const network::protocol::host::describe_reply& host = binding->description;
            sections.push_back(
                { .title = QStringLiteral("Connection"),
                  .rows = { row("host_id", host.host_id),
                            row("version", host.host_version),
                            row("build_id", host.build_id),
                            row("host", host.host_name),
                            row("zenoh id", binding->zenoh_id),
                            row("protocol", version(host.protocol_major, host.protocol_minor)),
                            row("world-host API", version(host.world_host_api_major, host.world_host_api_minor)),
                            row("debug mode", debug_mode(host.debug_mode)) } });
        }

        const avis::simulation::host_setup* setup =
            index < setups_.size() && setups_[index] ? &*setups_[index] : nullptr;
        const auto detail = std::ranges::find(details_.host_ids, id);
        const network::protocol::host::load_reply* reply = nullptr;
        if (detail != details_.host_ids.end())
        {
            const auto position = static_cast<std::size_t>(std::distance(details_.host_ids.begin(), detail));
            if (position < details_.hosts.size() && details_.hosts[position])
            {
                reply = &*details_.hosts[position];
            }
        }

        // The model, with the effective parameters once loaded (the setup's otherwise)
        panel_section model{ .title = QStringLiteral("Model") };
        if (setup != nullptr)
        {
            model.rows.push_back(row("name", setup->model.name));
        }
        for (panel_row& entry : parameter_rows(
                 reply != nullptr ? reply->effective_parameters :
                 setup != nullptr ? setup->model.parameters :
                                    std::string_view{}))
        {
            model.rows.push_back(std::move(entry));
        }
        if (!model.rows.empty())
        {
            sections.push_back(std::move(model));
        }

        // The sensors: what the host loaded, with Show in 3D on the lidars
        if (reply != nullptr)
        {
            for (const network::protocol::host::loaded_sensor& sensor : reply->sensors)
            {
                panel_section section{ .title = QStringLiteral("Sensor %1").arg(text(sensor.name)) };
                panel_row first = row(kind_name(sensor.kind), sensor.model);
                if (sensor.kind == network::protocol::world_host::sensor_kind::lidar)
                {
                    first.sensor = text(sensor.name);
                    first.shown = shown_.contains({ id, sensor.name });
                }
                section.rows.push_back(std::move(first));
                section.rows.push_back(row("sensor_id", std::format("{}", sensor.sensor_id)));
                section.rows.push_back(row("key", sensor.key));
                for (panel_row& entry : parameter_rows(sensor.effective_parameters))
                {
                    section.rows.push_back(std::move(entry));
                }
                sections.push_back(std::move(section));
            }
        }
        else if (setup != nullptr && !setup->sensors.empty())
        {
            panel_section section{ .title = QStringLiteral("Sensors") };
            for (const avis::simulation::sensor_entry& sensor : setup->sensors)
            {
                section.rows.push_back(row(sensor.name, avis::simulation::to_string(sensor.kind)));
            }
            sections.push_back(std::move(section));
        }

        // Privileged requests: those used this run are marked, those the setup switches off listed as off
        panel_section privileged{ .title = QStringLiteral("Privileged requests") };
        if (reply != nullptr)
        {
            for (const std::string& request : reply->privileged)
            {
                privileged.rows.push_back(row(request, "on this run", true));
            }
        }
        if (setup != nullptr)
        {
            if (!setup->privileged.ideal_objects)
            {
                privileged.rows.push_back(row("ideal_objects", "off"));
            }
            if (!setup->privileged.world_geometry)
            {
                privileged.rows.push_back(row("world_geometry", "off"));
            }
        }
        if (!privileged.rows.empty())
        {
            sections.push_back(std::move(privileged));
        }

        if (setup != nullptr && setup->actuation_delay != 0)
        {
            sections.push_back(
                { .title = QStringLiteral("Actuation"),
                  .rows = { row("delay", std::format("{} steps", setup->actuation_delay)) } });
        }

        if (const auto found = telemetry_.find(id); found != telemetry_.end())
        {
            sections.push_back(telemetry_section(found->second));
        }
        if (panel_section timings = timings_of(id); !timings.rows.empty())
        {
            sections.push_back(std::move(timings));
        }
        return sections;
    }
} // namespace avis::workbench::ui
