#ifndef AVIS_WORKBENCH_UI_PROCESS_PANELS_H
#define AVIS_WORKBENCH_UI_PROCESS_PANELS_H

// The World panel and the host panels (docs/design/12-workbench.md §6, docs/tasks/12-workbench.md §12.26): what the
// bound processes are and what they did this run, as sections of label and value rows that the QML draws the same
// way for every panel.
//
// - World: the connection and debug mode, the world catalogue, the GPU and its features, the run frame (from the
//   load reply), the telemetry's counters (tile residency and prefetch first), the last step's timing breakdown, and
//   the scene stream's rate.
// - Host (one per scenario host, a row of host_panels_model): the connection with build_id and debug mode, the model
//   and its effective parameters, the sensors with their effective parameters and keys (lidars with Show in 3D), the
//   privileged requests switched on this run and off in the setup, the actuation delay when not 0, the last step's
//   timings; and the host's debug layers, as a filter of the layer model.
//
// The timings and the stream rate come from the run history (timing.<process>.<phase>, stream.<source>.messages),
// refreshed at most 4 times a second while steps arrive.
//
// Threads: the GUI thread.

#include "simulation/gui_sink.h"
#include "simulation/remote_logs.h"
#include "simulation/run_history.h"
#include "simulation/session_binding.h"
#include "simulation/simulation_command.h"

#include "avis/network/protocol/common_types.h"
#include "avis/simulation/load_result.h"

#include <Eigen/Geometry>
#include <QAbstractListModel>
#include <QObject>
#include <QSortFilterProxyModel>
#include <QStringList>
#include <QTimer>
#include <QVariantList>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace avis::workbench::simulation
{
    struct connection_state;
} // namespace avis::workbench::simulation

namespace avis::workbench::ui
{
    // A section of a panel: { title, rows: [{ label, value, marked, sensor, shown }] }. `marked` highlights a row (a
    // privileged request used this run); `sensor` names a lidar whose row has a Show in 3D toggle, `shown` its state.
    struct panel_row
    {
        QString label;
        QString value;
        bool marked = false;
        QString sensor;
        bool shown = false;
    };

    struct panel_section
    {
        QString title;
        std::vector<panel_row> rows;
    };

    QVariantList to_variant(const std::vector<panel_section>& sections);

    // A capture's pose from the camera: its position, turned by the yaw of its view direction (the sensor frame's x
    // forward and z up, level)
    network::protocol::pose capture_pose(const Eigen::Affine3f& world_from_view);

    // The sensor model's parameters in a loaded sensor's effective parameters: their `parameters` block when there is
    // one, otherwise the whole text
    std::string sensor_model_parameters(const std::string& effective_parameters);

    // The layer model's rows of one host (12.23), for its host panel
    class host_layer_filter final : public QSortFilterProxyModel
    {
        Q_OBJECT

    public:
        host_layer_filter(QString host, QObject* parent = nullptr);

        // The layer model's setChecked for a row of the filter
        Q_INVOKABLE void setChecked(int row, bool on);

    protected:
        bool filterAcceptsRow(int source_row, const QModelIndex& source_parent) const override;

    private:
        QString host_;
    };

    class host_panels_model;

    class world_panel_model final : public QObject
    {
        Q_OBJECT
        Q_PROPERTY(bool bound READ bound NOTIFY changed)
        Q_PROPERTY(QString title READ title NOTIFY changed)
        Q_PROPERTY(QVariantList sections READ sections NOTIFY changed)

    public:
        explicit world_panel_model(QObject* parent = nullptr) : QObject{ parent } {}

        bool bound() const noexcept
        {
            return bound_;
        }

        const QString& title() const noexcept
        {
            return title_;
        }

        QVariantList sections() const
        {
            return to_variant(sections_);
        }

        const std::vector<panel_section>& section_list() const noexcept
        {
            return sections_;
        }

        void set(bool bound, QString title, std::vector<panel_section> sections);

    Q_SIGNALS:
        void changed();

    private:
        bool bound_ = false;
        QString title_ = QStringLiteral("World");
        std::vector<panel_section> sections_;
    };

    class host_panels_model final : public QAbstractListModel
    {
        Q_OBJECT
        Q_PROPERTY(int count READ count NOTIFY count_changed)

    public:
        enum roles
        {
            host_role = Qt::UserRole + 1, // the scenario's id for it
            bound_role,
            sections_role,
            layers_role, // the host's debug layers: a filter of the layer model
        };

        explicit host_panels_model(QObject* parent = nullptr) : QAbstractListModel{ parent } {}

        struct panel
        {
            QString host;
            bool bound = false;
            std::vector<panel_section> sections;
            std::unique_ptr<host_layer_filter> layers;
        };

        // Replaces the panels: the same hosts keep their rows (and their layer filters)
        void set(std::vector<panel> panels, QAbstractItemModel* layers);

        const std::vector<panel>& panels() const noexcept
        {
            return panels_;
        }

        int count() const noexcept
        {
            return static_cast<int>(panels_.size());
        }

        int rowCount(const QModelIndex& parent = {}) const override;
        QVariant data(const QModelIndex& index, int role) const override;
        QHash<int, QByteArray> roleNames() const override;

    Q_SIGNALS:
        void count_changed();

    private:
        std::vector<panel> panels_;
    };

    // Owns the two models and builds them from what the Workbench knows
    class process_panels final : public QObject
    {
        Q_OBJECT
        Q_PROPERTY(QObject* world READ world CONSTANT)
        Q_PROPERTY(QObject* hosts READ hosts CONSTANT)
        // The viewport's context menu (12.28): the World's lidar models to capture with, the hosts' loaded lidars to
        // check ({host, sensor, label} maps), and the one checked ("host/sensor", empty when off)
        Q_PROPERTY(QStringList lidarModels READ lidar_models NOTIFY sensors_changed)
        Q_PROPERTY(QVariantList checkableLidars READ checkable_lidars NOTIFY sensors_changed)
        Q_PROPERTY(QString checkedLidar READ checked_lidar NOTIFY sensors_changed)

    public:
        using post_function = std::function<void(simulation::simulation_command)>;
        // The camera's pose for a capture; none without a view
        using pose_function = std::function<std::optional<network::protocol::pose>()>;

        // The history and the layer model outlive the object; `post` sends Show in 3D to the simulation thread
        process_panels(
            const simulation::run_history& history,
            QAbstractItemModel& layers,
            post_function post,
            QObject* parent = nullptr);

        QObject* world() noexcept
        {
            return &world_;
        }

        QObject* hosts() noexcept
        {
            return &hosts_;
        }

        world_panel_model& world_panel() noexcept
        {
            return world_;
        }

        host_panels_model& host_panels() noexcept
        {
            return hosts_;
        }

        void set_connections(const simulation::connection_state& state);
        // The open run: the scenario's hosts, and their setups (model, privileged switches, actuation delay)
        void set_run(const avis::simulation::run_files& run);
        // A load finished: the World's and the hosts' replies
        void set_run_details(simulation::run_details details);
        void add_telemetry(const std::vector<simulation::remote_telemetry>& telemetry);
        // A step was appended to the history: the timings refresh soon
        void step_appended();
        // A run started: the last run's timings and telemetry go
        void run_started();

        // Show in 3D: a lidar of a host, by the scenario's id and the sensor's name
        Q_INVOKABLE void setLidarShown(const QString& host, const QString& sensor, bool shown);

        // Rebuilds both panels now (the timer's work; tests)
        void rebuild();

        void set_camera_pose(pose_function pose)
        {
            camera_pose_ = std::move(pose);
        }

        QStringList lidar_models() const;
        QVariantList checkable_lidars() const;
        QString checked_lidar() const;

        // A one-shot capture with one of the World's lidar models from the camera's pose
        Q_INVOKABLE void captureLidar(const QString& model);
        // The sensor check of a host's loaded lidar, with its model and parameters; an empty host turns it off
        Q_INVOKABLE void checkSensor(const QString& host, const QString& sensor);

    Q_SIGNALS:
        void sensors_changed();

    private:
        std::vector<panel_section> build_world() const;
        std::vector<panel_section> build_host(std::size_t index, const std::string& id) const;
        panel_section timings_of(const std::string& process) const;

        const simulation::run_history& history_;
        QAbstractItemModel& layers_;
        post_function post_;
        world_panel_model world_;
        host_panels_model hosts_;
        QTimer refresh_;

        std::optional<simulation::bound_world> world_binding_;
        std::vector<simulation::bound_host> host_bindings_;
        std::vector<std::string> scenario_hosts_;
        std::vector<std::optional<avis::simulation::host_setup>> setups_;
        simulation::run_details details_;
        std::map<std::string, network::protocol::telemetry, std::less<>> telemetry_; // by source
        std::set<std::pair<std::string, std::string>> shown_; // (host, lidar)
        pose_function camera_pose_;
        std::optional<std::pair<std::string, std::string>> checked_; // (host, lidar)
    };
} // namespace avis::workbench::ui

#endif
