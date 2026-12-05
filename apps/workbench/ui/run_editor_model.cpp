#include "ui/run_editor_model.h"

#include "simulation/connection_thread.h"
#include "ui/parameter_yaml.h"

#include "avis/simulation/catalogue.h"
#include "avis/simulation/literals.h"
#include "avis/simulation/parameter_schema.h"
#include "avis/simulation/run_files_protocol.h"
#include "avis/simulation/run_files_validation.h"

#include <QDir>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <numbers>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace avis::workbench::ui
{
    namespace
    {
        namespace sim = avis::simulation;

        QString q(const std::string_view text)
        {
            return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
        }

        std::string utf8(const QString& text)
        {
            return text.toStdString();
        }

        QString number_text(const double value)
        {
            return q(std::format("{}", value));
        }

        std::string trimmed(const QString& text)
        {
            return utf8(text.trimmed());
        }

        std::optional<double> parse_number(const QString& text)
        {
            const std::string value = trimmed(text);
            double out = 0.0;
            const auto [end, failure] = std::from_chars(value.data(), value.data() + value.size(), out);
            if (failure != std::errc{} || end != value.data() + value.size() || value.empty() || !std::isfinite(out))
            {
                return std::nullopt;
            }
            return out;
        }

        template<typename Integer>
        std::optional<Integer> parse_integer(const QString& text)
        {
            const std::string value = trimmed(text);
            Integer out{};
            const auto [end, failure] = std::from_chars(value.data(), value.data() + value.size(), out);
            if (failure != std::errc{} || end != value.data() + value.size() || value.empty())
            {
                return std::nullopt;
            }
            return out;
        }

        std::vector<QString> split_list(const QString& text)
        {
            std::vector<QString> parts;
            for (const QString& part : text.split(QLatin1Char(','), Qt::KeepEmptyParts))
            {
                parts.push_back(part.trimmed());
            }
            return parts;
        }

        QString index_path(const std::string_view base, const std::size_t index)
        {
            return q(std::format("{}[{}]", base, index));
        }

        // A spawn pose as "x, y, yaw" or "x, y, z, yaw"
        QString pose_text(const sim::setup_pose& pose)
        {
            if (pose.z)
            {
                return q(std::format("{}, {}, {}, {}", pose.x, pose.y, *pose.z, sim::format_angle(pose.yaw)));
            }
            return q(std::format("{}, {}, {}", pose.x, pose.y, sim::format_angle(pose.yaw)));
        }

        std::optional<sim::setup_pose> parse_pose(const QString& text)
        {
            const std::vector<QString> parts = split_list(text);
            if (parts.size() != 3 && parts.size() != 4)
            {
                return std::nullopt;
            }
            sim::setup_pose pose;
            const auto x = parse_number(parts[0]);
            const auto y = parse_number(parts[1]);
            if (!x || !y)
            {
                return std::nullopt;
            }
            pose.x = *x;
            pose.y = *y;
            if (parts.size() == 4)
            {
                const auto z = parse_number(parts[2]);
                if (!z)
                {
                    return std::nullopt;
                }
                pose.z = *z;
            }
            const auto yaw = sim::parse_angle(utf8(parts.back()));
            if (!yaw)
            {
                return std::nullopt;
            }
            pose.yaw = yaw->value;
            return pose;
        }

        QString mount_text(const sim::mount_pose& mount)
        {
            return q(
                std::format(
                    "{}, {}, {}, {}, {}, {}",
                    mount.position[0],
                    mount.position[1],
                    mount.position[2],
                    sim::format_angle(mount.rotation[0]),
                    sim::format_angle(mount.rotation[1]),
                    sim::format_angle(mount.rotation[2])));
        }

        std::optional<sim::mount_pose> parse_mount(const QString& text)
        {
            const std::vector<QString> parts = split_list(text);
            if (parts.size() != 6)
            {
                return std::nullopt;
            }
            sim::mount_pose mount;
            for (std::size_t i = 0; i < 3; ++i)
            {
                const auto value = parse_number(parts[i]);
                const auto angle = sim::parse_angle(utf8(parts[i + 3]));
                if (!value || !angle)
                {
                    return std::nullopt;
                }
                mount.position[i] = *value;
                mount.rotation[i] = angle->value;
            }
            return mount;
        }

        QString sun_text(const std::variant<sim::world_sun, sim::sun_override>& sun)
        {
            if (const auto* own = std::get_if<sim::sun_override>(&sun))
            {
                return q(
                    std::format(
                        "{}, {}, {}",
                        sim::format_angle(own->azimuth),
                        sim::format_angle(own->elevation),
                        own->illuminance));
            }
            return QStringLiteral("world");
        }

        std::optional<std::variant<sim::world_sun, sim::sun_override>> parse_sun(const QString& text)
        {
            if (text.trimmed() == QStringLiteral("world"))
            {
                return sim::world_sun{};
            }
            const std::vector<QString> parts = split_list(text);
            if (parts.size() != 3)
            {
                return std::nullopt;
            }
            const auto azimuth = sim::parse_angle(utf8(parts[0]));
            const auto elevation = sim::parse_angle(utf8(parts[1]));
            const auto illuminance = parse_number(parts[2]);
            if (!azimuth || !elevation || !illuminance)
            {
                return std::nullopt;
            }
            return sim::sun_override{ azimuth->value, elevation->value, *illuminance };
        }

        QString join(const std::vector<std::string>& items)
        {
            QStringList out;
            for (const std::string& item : items)
            {
                out.push_back(q(item));
            }
            return out.join(QStringLiteral(", "));
        }

        std::vector<std::string> split_names(const QString& text)
        {
            std::vector<std::string> out;
            for (const QString& part : split_list(text))
            {
                if (!part.isEmpty())
                {
                    out.push_back(utf8(part));
                }
            }
            return out;
        }

        template<typename T>
        QStringList enum_names(std::initializer_list<T> values)
        {
            QStringList out;
            for (const T value : values)
            {
                out.push_back(q(sim::to_string(value)));
            }
            return out;
        }

        const QString invalid_number = QStringLiteral("must be a number");
        const QString invalid_integer = QStringLiteral("must be a whole number");

        QString duration_check(const QString& text)
        {
            const auto parsed = sim::parse_duration(trimmed(text));
            return parsed ? QString{} : q(parsed.error().message);
        }

        QString parameter_hint(const sim::parameter_field& field)
        {
            QStringList parts;
            parts.push_back(q(sim::to_string(field.type)));
            if (!field.unit.empty())
            {
                parts.push_back(q(field.unit));
            }
            if (field.minimum || field.maximum)
            {
                parts.push_back(
                    q(std::format(
                        "{} to {}",
                        field.minimum ? std::format("{}", *field.minimum) : std::string{ "…" },
                        field.maximum ? std::format("{}", *field.maximum) : std::string{ "…" })));
            }
            if (!field.default_yaml.empty())
            {
                parts.push_back(QStringLiteral("default ") + q(field.default_yaml));
            }
            QString hint = parts.join(QStringLiteral(", "));
            if (!field.description.empty())
            {
                hint += QStringLiteral(": ") + q(field.description);
            }
            return hint;
        }

        // The leaf fields of a schema, with their dotted paths
        void leaf_fields(
            const std::vector<sim::parameter_field>& fields,
            const std::string& prefix,
            std::vector<std::pair<std::string, const sim::parameter_field*>>& out)
        {
            for (const sim::parameter_field& field : fields)
            {
                const std::string path = prefix.empty() ? field.name : prefix + "." + field.name;
                if (field.type == sim::parameter_type::map)
                {
                    leaf_fields(field.fields, path, out);
                }
                else
                {
                    out.emplace_back(path, &field);
                }
            }
        }

        bool path_matches(const std::string_view row, const std::string_view problem)
        {
            if (row.empty())
            {
                return false;
            }
            if (problem == row)
            {
                return true;
            }
            return problem.size() > row.size() && problem.starts_with(row) &&
                   (problem[row.size()] == '.' || problem[row.size()] == '[');
        }

        std::filesystem::path local_path(const QUrl& url)
        {
            const QString file = url.isLocalFile() ? url.toLocalFile() : url.toString();
            return std::filesystem::path{ QDir::toNativeSeparators(file).toStdWString() };
        }
    } // namespace

    // ---- problems_model ----

    void problems_model::set_problems(std::vector<sim::diagnostic> problems, const tab_of_path& tab_of)
    {
        beginResetModel();
        problems_ = std::move(problems);
        tabs_.clear();
        for (const sim::diagnostic& problem : problems_)
        {
            tabs_.push_back(tab_of ? tab_of(problem.path) : 0);
        }
        endResetModel();
        Q_EMIT counts_changed();
    }

    int problems_model::errors() const noexcept
    {
        return static_cast<int>(sim::count(problems_, sim::diagnostic_severity::error));
    }

    int problems_model::warnings() const noexcept
    {
        return static_cast<int>(sim::count(problems_, sim::diagnostic_severity::warning));
    }

    int problems_model::rowCount(const QModelIndex& parent) const
    {
        return parent.isValid() ? 0 : static_cast<int>(problems_.size());
    }

    QVariant problems_model::data(const QModelIndex& index, const int role) const
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= rowCount())
        {
            return {};
        }
        const sim::diagnostic& problem = problems_[static_cast<std::size_t>(index.row())];
        switch (role)
        {
        case Qt::DisplayRole:
            return q(sim::format_diagnostic(problem));
        case severity_role:
            return q(sim::to_string(problem.severity));
        case path_role:
            return q(problem.path);
        case message_role:
            return q(problem.message);
        case location_role:
            if (problem.location)
            {
                return q(
                    std::format("{}:{}:{}", problem.location->file, problem.location->line, problem.location->column));
            }
            return QString{};
        case tab_role:
            return tabs_[static_cast<std::size_t>(index.row())];
        default:
            return {};
        }
    }

    QHash<int, QByteArray> problems_model::roleNames() const
    {
        return { { Qt::DisplayRole, "display" }, { severity_role, "severity" }, { path_role, "path" },
                 { message_role, "message" },    { location_role, "location" }, { tab_role, "tab" } };
    }

    // ---- run_editor_model ----

    run_editor_model::run_editor_model(io::io_context& io, QObject* parent) : QAbstractListModel{ parent }, files_{ io }
    {
        files_.set_editing_allowed([this]() { return stopped_; });
        QObject::connect(&undo_, &QUndoStack::indexChanged, this, &run_editor_model::undo_changed);
        QObject::connect(&undo_, &QUndoStack::canUndoChanged, this, &run_editor_model::undo_changed);
        QObject::connect(&undo_, &QUndoStack::canRedoChanged, this, &run_editor_model::undo_changed);
        // The autosave's 2 minutes, checked every 10 s
        autosave_timer_.setInterval(std::chrono::seconds{ 10 });
        QObject::connect(
            &autosave_timer_,
            &QTimer::timeout,
            this,
            [this]()
            {
                const auto now = simulation::run_file_model::clock::now();
                if (files_.autosave_due(now))
                {
                    (void)files_.autosave(now);
                }
            });
        autosave_timer_.start();
        refresh();
    }

    run_editor_model::~run_editor_model()
    {
        // The commands refer to the document
        undo_.clear();
    }

    void run_editor_model::set_stopped(const bool stopped)
    {
        if (stopped_ == stopped)
        {
            return;
        }
        stopped_ = stopped;
        if (stopped_ && message_.startsWith(QStringLiteral("The run can be edited")))
        {
            set_message({});
        }
        Q_EMIT editing_allowed_changed();
        Q_EMIT dataChanged(index(0), index(rowCount() - 1), { editable_role });
    }

    void run_editor_model::set_connections(const simulation::connection_state& state)
    {
        std::optional<sim::world_catalogue> world;
        if (state.world)
        {
            world = sim::to_world_catalogue(state.world->description);
        }
        std::vector<sim::host_catalogue> hosts;
        const sim::run_files& run = files_.document().files();
        if (run.scenario_file.parsed.value)
        {
            // In scenario order, up to the first host without a bound process
            for (const sim::host_entry& host : run.scenario_file.parsed.value->hosts)
            {
                const auto bound = std::ranges::find(state.hosts, host.id, &simulation::bound_host::slot);
                if (bound == state.hosts.end())
                {
                    break;
                }
                hosts.push_back(sim::to_host_catalogue(bound->description));
            }
        }
        set_catalogues(std::move(world), std::move(hosts));
    }

    void run_editor_model::set_catalogues(
        std::optional<sim::world_catalogue> world, std::vector<sim::host_catalogue> hosts)
    {
        if (world == files_.world_catalogue() && hosts == files_.host_catalogues())
        {
            return;
        }
        files_.set_catalogues(std::move(world), std::move(hosts));
        refresh();
    }

    void run_editor_model::set_load_problems(const std::vector<sim::diagnostic>& problems)
    {
        files_.set_load_problems(problems);
        refresh();
    }

    void run_editor_model::autosave_now()
    {
        (void)files_.autosave(simulation::run_file_model::clock::now());
    }

    bool run_editor_model::ground_clicked(const Eigen::Vector3f& origin, const Eigen::Vector3f& direction)
    {
        if (picking_spawn_ == -1)
        {
            return false;
        }
        const int target = picking_spawn_;
        picking_spawn_ = -1;
        Q_EMIT picking_spawn_changed();
        if (direction.z() >= -1e-6f)
        {
            set_message(QStringLiteral("Pick spawn: click on the ground, below the horizon"));
            return true;
        }
        const float distance = -origin.z() / direction.z();
        const Eigen::Vector3f hit = origin + distance * direction;
        sim::setup_pose pose;
        pose.x = hit.x();
        pose.y = hit.y();
        // Facing where the camera looks
        pose.yaw = sim::angle::from_degrees(
            std::round(
                std::atan2(static_cast<double>(direction.y()), static_cast<double>(direction.x())) * 180.0 /
                std::numbers::pi));
        sim::run_document& document = files_.document();
        using placement = std::variant<sim::route_spawn, sim::pose_spawn>;
        if (target >= 0)
        {
            push(
                std::make_unique<commands::setter_command<placement>>(
                    QStringLiteral("Pick Spawn"),
                    [&document, target](placement value)
                    { return document.set_spawn_placement(static_cast<std::size_t>(target), std::move(value)); },
                    placement{ sim::pose_spawn{ pose } },
                    hooks()));
            return true;
        }
        const sim::run_files& run = document.files();
        const std::size_t count =
            run.world_file && run.world_file->parsed.value ? run.world_file->parsed.value->spawns.size() : 0;
        push(
            std::make_unique<commands::insert_command<sim::spawn_point>>(
                QStringLiteral("Pick New Spawn"),
                [&document](const std::size_t at, sim::spawn_point value)
                { return document.add_spawn(at, std::move(value)); },
                [&document](const std::size_t at) { return document.remove_spawn(at); },
                count,
                sim::spawn_point{ .name = std::format("spawn-{}", count + 1), .placement = sim::pose_spawn{ pose } },
                true,
                hooks()));
        return true;
    }

    QStringList run_editor_model::tabs() const
    {
        QStringList out;
        const sim::run_files& run = files_.document().files();
        for (const sim::document_tab& tab : files_.document().tabs())
        {
            QString name;
            switch (tab.file.kind)
            {
            case sim::run_file_kind::scenario:
                name = QStringLiteral("Scenario");
                break;
            case sim::run_file_kind::world_setup:
                name = QStringLiteral("World Setup");
                break;
            case sim::run_file_kind::host_setup:
                {
                    QStringList ids;
                    for (const std::size_t host : tab.hosts)
                    {
                        ids.push_back(host < run.hosts.size() ? q(run.hosts[host].id) : QString::number(host));
                    }
                    name = QStringLiteral("Host Setup (") + ids.join(QStringLiteral(", ")) + QLatin1Char(')');
                    break;
                }
            }
            if (tab.state.dirty)
            {
                name += QStringLiteral(" •");
            }
            out.push_back(name);
        }
        return out;
    }

    void run_editor_model::set_current_tab(const int tab)
    {
        const int count = static_cast<int>(files_.document().tabs().size());
        const int clamped = std::clamp(tab, 0, std::max(0, count - 1));
        if (clamped == current_tab_)
        {
            return;
        }
        current_tab_ = clamped;
        focus_path_.clear();
        Q_EMIT focus_changed();
        Q_EMIT current_tab_changed();
        refresh();
    }

    QString run_editor_model::current_kind() const
    {
        const auto tabs = files_.document().tabs();
        if (current_tab_ < 0 || current_tab_ >= static_cast<int>(tabs.size()))
        {
            return QStringLiteral("scenario");
        }
        return q(sim::to_string(tabs[static_cast<std::size_t>(current_tab_)].file.kind));
    }

    QString run_editor_model::scenario_path() const
    {
        return QString::fromStdWString(files_.scenario_path().wstring());
    }

    QStringList run_editor_model::changed_files() const
    {
        QStringList out;
        for (const sim::pin_status& pin : files_.changed_files())
        {
            out.push_back(
                QString::fromStdWString(pin.file.wstring()) + QStringLiteral(" (") + q(pin.path) + QLatin1Char(')'));
        }
        return out;
    }

    int run_editor_model::tab_of(const std::string& path) const
    {
        const sim::run_document& document = files_.document();
        const std::vector<sim::document_tab> tabs = document.tabs();
        const auto find_tab = [&](const sim::run_file_kind kind, const std::optional<std::size_t> host = std::nullopt)
        {
            for (std::size_t i = 0; i < tabs.size(); ++i)
            {
                if (tabs[i].file.kind == kind && (!host || std::ranges::contains(tabs[i].hosts, *host)))
                {
                    return static_cast<int>(i);
                }
            }
            return 0;
        };
        const bool scenario_reference = path == "world.setup" || path == "world.hash" ||
                                        path.starts_with("world.setup.") || path.starts_with("world.hash.");
        if ((path == "world" || path.starts_with("world.") || path.starts_with("world[")) && !scenario_reference)
        {
            return find_tab(sim::run_file_kind::world_setup);
        }
        const auto& hosts = document.files().hosts;
        for (std::size_t i = 0; i < hosts.size(); ++i)
        {
            const std::string& id = hosts[i].id.empty() ? std::string{ "host" } : hosts[i].id;
            if (path == id || path.starts_with(id + "."))
            {
                return find_tab(sim::run_file_kind::host_setup, i);
            }
        }
        return 0;
    }

    // ---- File commands

    void run_editor_model::after_replace()
    {
        undo_.clear();
        picking_spawn_ = -1;
        Q_EMIT picking_spawn_changed();
        current_tab_ = 0;
        focus_path_.clear();
        Q_EMIT focus_changed();
        Q_EMIT current_tab_changed();
        refresh();
        Q_EMIT run_changed();
    }

    void run_editor_model::newRun()
    {
        files_.new_run();
        set_message({});
        after_replace();
    }

    bool run_editor_model::open(const QUrl& file)
    {
        return openPath(QString::fromStdWString(local_path(file).wstring()));
    }

    bool run_editor_model::openPath(const QString& path)
    {
        const std::filesystem::path file{ path.toStdWString() };
        if (result<void> opened = files_.open(file); !opened)
        {
            set_message(QStringLiteral("%1 couldn't be opened: %2").arg(path, q(opened.error().message)));
            return false;
        }
        set_message({});
        after_replace();
        Q_EMIT file_used(scenario_path());
        return true;
    }

    bool run_editor_model::save()
    {
        if (result<void> saved = files_.save(); !saved)
        {
            set_message(QStringLiteral("The run couldn't be saved: %1").arg(q(saved.error().message)));
            refresh();
            return false;
        }
        set_message({});
        refresh();
        Q_EMIT run_changed();
        Q_EMIT file_used(scenario_path());
        return true;
    }

    bool run_editor_model::saveAs(const QUrl& file)
    {
        const auto tabs = files_.document().tabs();
        if (tabs.empty())
        {
            return false;
        }
        const sim::document_file target =
            tabs[static_cast<std::size_t>(std::clamp(current_tab_, 0, static_cast<int>(tabs.size()) - 1))].file;
        if (target.kind != sim::run_file_kind::scenario && files_.scenario_path().empty())
        {
            set_message(QStringLiteral("Save the scenario first: its setups are saved relative to it"));
            return false;
        }
        if (result<void> saved = files_.save_as(target, local_path(file)); !saved)
        {
            set_message(QStringLiteral("The run couldn't be saved: %1").arg(q(saved.error().message)));
            refresh();
            return false;
        }
        set_message({});
        refresh();
        Q_EMIT run_changed();
        Q_EMIT file_used(scenario_path());
        return true;
    }

    bool run_editor_model::exportRun(const QUrl& folder)
    {
        if (result<void> exported = files_.export_to(local_path(folder)); !exported)
        {
            set_message(QStringLiteral("The run couldn't be exported: %1").arg(q(exported.error().message)));
            return false;
        }
        set_message({});
        return true;
    }

    bool run_editor_model::revertRun()
    {
        if (result<void> reverted = files_.revert(); !reverted)
        {
            set_message(QStringLiteral("The run couldn't be reverted: %1").arg(q(reverted.error().message)));
            return false;
        }
        set_message({});
        after_replace();
        return true;
    }

    void run_editor_model::acceptChanges()
    {
        (void)files_.accept_changes();
        refresh();
        Q_EMIT run_changed();
    }

    void run_editor_model::undo()
    {
        if (refuse_if_running())
        {
            return;
        }
        undo_.undo();
    }

    void run_editor_model::redo()
    {
        if (refuse_if_running())
        {
            return;
        }
        undo_.redo();
    }

    bool run_editor_model::refuse_if_running()
    {
        if (stopped_)
        {
            return false;
        }
        set_message(QStringLiteral("The run can be edited only while the simulation is stopped"));
        return true;
    }

    // ---- Rows

    QString run_editor_model::check(const int row, const QString& text) const
    {
        if (row < 0 || row >= rowCount())
        {
            return QStringLiteral("no such row");
        }
        const field& f = fields_[static_cast<std::size_t>(row)];
        return f.check ? f.check(text) : QString{};
    }

    bool run_editor_model::setValue(const int row, const QString& text)
    {
        if (row < 0 || row >= rowCount())
        {
            return false;
        }
        const field& f = fields_[static_cast<std::size_t>(row)];
        if (!f.make)
        {
            return false;
        }
        if (!f.presentation && refuse_if_running())
        {
            return false;
        }
        if (f.check)
        {
            if (const QString problem = f.check(text); !problem.isEmpty())
            {
                return false;
            }
        }
        if (text == f.value)
        {
            return true;
        }
        std::unique_ptr<QUndoCommand> command = f.make(text);
        if (command == nullptr)
        {
            return false;
        }
        const int before = undo_.count();
        push(std::move(command));
        return undo_.count() > before || undo_.index() > 0;
    }

    int run_editor_model::indexOfPath(const QString& path) const
    {
        const std::string wanted = utf8(path);
        int best = -1;
        std::size_t best_length = 0;
        for (std::size_t i = 0; i < fields_.size(); ++i)
        {
            const std::string row = utf8(fields_[i].path);
            if (row == wanted)
            {
                return static_cast<int>(i);
            }
            if (path_matches(row, wanted) && row.size() > best_length)
            {
                best = static_cast<int>(i);
                best_length = row.size();
            }
        }
        if (best < 0)
        {
            // A problem under a row's parent ("world.spawns[1]" for "world.spawns[1].on_route" without that row)
            for (std::size_t i = 0; i < fields_.size(); ++i)
            {
                if (path_matches(wanted, utf8(fields_[i].path)))
                {
                    return static_cast<int>(i);
                }
            }
        }
        return best;
    }

    void run_editor_model::jumpTo(const QString& path)
    {
        set_current_tab(tab_of(utf8(path)));
        focus_path_ = path;
        Q_EMIT focus_changed();
    }

    commands::command_hooks run_editor_model::hooks()
    {
        return { .applied =
                     [this]()
                 {
                     files_.edited();
                     refresh();
                     Q_EMIT run_changed();
                 },
                 .failed = [this](const error& failure) { set_message(q(failure.message)); } };
    }

    void run_editor_model::push(std::unique_ptr<QUndoCommand> command)
    {
        // A command that refused in its first redo is obsolete: push deletes it
        undo_.push(command.release());
    }

    void run_editor_model::set_message(const QString& text)
    {
        if (message_ != text)
        {
            message_ = text;
            Q_EMIT message_changed();
        }
    }

    void run_editor_model::refresh()
    {
        const auto tabs = files_.document().tabs();
        current_tab_ = std::clamp(current_tab_, 0, std::max(0, static_cast<int>(tabs.size()) - 1));
        std::vector<field> rows;
        if (!tabs.empty())
        {
            const sim::document_tab& tab = tabs[static_cast<std::size_t>(current_tab_)];
            switch (tab.file.kind)
            {
            case sim::run_file_kind::scenario:
                rows = build_scenario();
                break;
            case sim::run_file_kind::world_setup:
                rows = build_world();
                break;
            case sim::run_file_kind::host_setup:
                rows = build_host_setup(tab.file.host);
                break;
            }
        }
        problems_.set_problems(files_.problems(), [this](const std::string& path) { return tab_of(path); });

        // The same rows with other values keep their delegates (an edit from one of them)
        const bool same_shape = std::ranges::equal(
            rows,
            fields_,
            [](const field& a, const field& b)
            { return a.path == b.path && a.kind == b.kind && a.section == b.section && a.options == b.options; });
        if (same_shape)
        {
            fields_ = std::move(rows);
            if (!fields_.empty())
            {
                Q_EMIT dataChanged(index(0), index(rowCount() - 1));
            }
        }
        else
        {
            beginResetModel();
            fields_ = std::move(rows);
            endResetModel();
        }
        Q_EMIT files_changed();

        QStringList ids;
        if (const auto& scenario = files_.document().files().scenario_file.parsed.value)
        {
            for (const sim::host_entry& host : scenario->hosts)
            {
                ids.push_back(q(host.id));
            }
        }
        if (ids != host_ids_)
        {
            host_ids_ = ids;
            Q_EMIT scenario_hosts_changed(host_ids_);
        }
    }

    int run_editor_model::rowCount(const QModelIndex& parent) const
    {
        return parent.isValid() ? 0 : static_cast<int>(fields_.size());
    }

    QVariant run_editor_model::data(const QModelIndex& index, const int role) const
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= rowCount())
        {
            return {};
        }
        const field& f = fields_[static_cast<std::size_t>(index.row())];
        switch (role)
        {
        case Qt::DisplayRole:
        case label_role:
            return f.label;
        case path_role:
            return f.path;
        case section_role:
            return f.section;
        case kind_role:
            return f.kind;
        case value_role:
            return f.value;
        case options_role:
            return f.options;
        case hint_role:
            return f.hint;
        case problem_role:
            {
                const std::string row = utf8(f.path);
                for (const sim::diagnostic& problem : problems_.problems())
                {
                    if (path_matches(row, problem.path) &&
                        (f.kind != QStringLiteral("multiline") || problem.path == row))
                    {
                        return q(problem.message);
                    }
                }
                return QString{};
            }
        case editable_role:
            return f.make != nullptr && (f.presentation || stopped_);
        case item_role:
            return f.item;
        default:
            return {};
        }
    }

    QHash<int, QByteArray> run_editor_model::roleNames() const
    {
        return { { path_role, "path" }, { section_role, "section" }, { label_role, "label" },
                 { kind_role, "kind" }, { value_role, "value" },     { options_role, "options" },
                 { hint_role, "hint" }, { problem_role, "problem" }, { editable_role, "editable" },
                 { item_role, "item" } };
    }

    // ---- The rows of each file

    namespace
    {
        template<typename V>
        std::unique_ptr<QUndoCommand>
            setter(const QString& label, std::function<result<V>(V)> set, V value, commands::command_hooks hooks)
        {
            return std::make_unique<commands::setter_command<V>>(
                QStringLiteral("Edit ") + label, std::move(set), std::move(value), std::move(hooks));
        }

        run_editor_model::field
            read_only(QString path, QString section, QString label, QString value, QString hint = {})
        {
            return { .path = std::move(path),
                     .section = std::move(section),
                     .label = std::move(label),
                     .kind = QStringLiteral("readonly"),
                     .value = std::move(value),
                     .hint = std::move(hint) };
        }
    } // namespace

    std::vector<run_editor_model::field> run_editor_model::build_scenario()
    {
        std::vector<field> out;
        sim::run_document& document = files_.document();
        const sim::run_files& run = document.files();
        if (!run.scenario_file.parsed.value)
        {
            out.push_back(read_only(
                {},
                QStringLiteral("Scenario"),
                QStringLiteral("Scenario"),
                QStringLiteral("The scenario didn't parse: see Problems")));
            return out;
        }
        const sim::scenario& scenario = *run.scenario_file.parsed.value;
        const auto h = [this]() { return hooks(); };

        const auto text_field = [&](QString path,
                                    QString section,
                                    QString label,
                                    const std::string& value,
                                    std::function<result<std::string>(std::string)> set,
                                    QString kind = QStringLiteral("text"))
        {
            field f{ .path = std::move(path),
                     .section = std::move(section),
                     .label = label,
                     .kind = std::move(kind),
                     .value = q(value) };
            f.make = [set = std::move(set), label, h](const QString& text)
            { return setter<std::string>(label, set, utf8(text), h()); };
            out.push_back(std::move(f));
        };

        const QString general = QStringLiteral("Scenario");
        text_field(
            QStringLiteral("name"),
            general,
            QStringLiteral("Name"),
            scenario.name,
            [&document](std::string v) { return document.set_scenario_name(std::move(v)); });
        text_field(
            QStringLiteral("description"),
            general,
            QStringLiteral("Description"),
            scenario.description,
            [&document](std::string v) { return document.set_scenario_description(std::move(v)); },
            QStringLiteral("multiline"));
        out.push_back(read_only(
            QStringLiteral("world.setup"),
            general,
            QStringLiteral("World setup"),
            q(scenario.world.path),
            scenario.world.hash ? QStringLiteral("hash ") + q(sim::format_hash(*scenario.world.hash)) :
                                  QStringLiteral("not pinned yet")));

        // Simulation
        const QString simulation_section = QStringLiteral("Simulation");
        {
            field f{ .path = QStringLiteral("simulation.timestep"),
                     .section = simulation_section,
                     .label = QStringLiteral("Timestep"),
                     .value = q(sim::format_duration(scenario.simulation.timestep)),
                     .hint = QStringLiteral("10ms, 20ms, …") };
            f.check = duration_check;
            f.make = [&document, h](const QString& text)
            {
                return setter<sim::simulation_duration>(
                    QStringLiteral("Timestep"),
                    [&document](sim::simulation_duration v) { return document.set_timestep(v); },
                    *sim::parse_duration(trimmed(text)),
                    h());
            };
            out.push_back(std::move(f));
        }
        {
            field f{ .path = QStringLiteral("simulation.random_seed"),
                     .section = simulation_section,
                     .label = QStringLiteral("Random seed"),
                     .kind = QStringLiteral("integer"),
                     .value = QString::number(scenario.simulation.random_seed) };
            f.check = [](const QString& text)
            { return parse_integer<std::uint64_t>(text) ? QString{} : invalid_integer; };
            f.make = [&document, h](const QString& text)
            {
                return setter<std::uint64_t>(
                    QStringLiteral("Random Seed"),
                    [&document](std::uint64_t v) { return document.set_random_seed(v); },
                    *parse_integer<std::uint64_t>(text),
                    h());
            };
            out.push_back(std::move(f));
        }
        {
            using duration_value = std::variant<sim::recorded_duration, sim::simulation_duration>;
            const auto* fixed = std::get_if<sim::simulation_duration>(&scenario.simulation.duration);
            field f{ .path = QStringLiteral("simulation.duration"),
                     .section = simulation_section,
                     .label = QStringLiteral("Duration"),
                     .value = fixed != nullptr ? q(sim::format_duration(*fixed)) : QStringLiteral("recorded"),
                     .hint = QStringLiteral("recorded (the window), or a duration: 60s") };
            const auto parse = [](const QString& text) -> std::optional<duration_value>
            {
                if (text.trimmed() == QStringLiteral("recorded"))
                {
                    return sim::recorded_duration{};
                }
                if (auto parsed = sim::parse_duration(trimmed(text)))
                {
                    return *parsed;
                }
                return std::nullopt;
            };
            f.check = [parse](const QString& text)
            { return parse(text) ? QString{} : QStringLiteral("recorded, or a duration such as 60s"); };
            f.make = [&document, h, parse](const QString& text)
            {
                return setter<duration_value>(
                    QStringLiteral("Duration"),
                    [&document](duration_value v) { return document.set_duration(v); },
                    *parse(text),
                    h());
            };
            out.push_back(std::move(f));
        }
        {
            field f{ .path = QStringLiteral("simulation.time_scale"),
                     .section = simulation_section,
                     .label = QStringLiteral("Time scale"),
                     .kind = QStringLiteral("number"),
                     .value = number_text(scenario.simulation.time_scale),
                     .hint = QStringLiteral("the initial speed: 0.1 to 10") };
            f.check = [](const QString& text) { return parse_number(text) ? QString{} : invalid_number; };
            f.make = [&document, h](const QString& text)
            {
                return setter<double>(
                    QStringLiteral("Time Scale"),
                    [&document](double v) { return document.set_time_scale(v); },
                    *parse_number(text),
                    h());
            };
            out.push_back(std::move(f));
        }

        // Hosts
        QStringList spawn_names;
        QStringList route_names{ QString{} };
        if (run.world_file && run.world_file->parsed.value)
        {
            for (const sim::spawn_point& spawn : run.world_file->parsed.value->spawns)
            {
                spawn_names.push_back(q(spawn.name));
            }
            for (const sim::route_definition& route : run.world_file->parsed.value->routes)
            {
                route_names.push_back(q(sim::route_name(route)));
            }
        }
        for (std::size_t i = 0; i < scenario.hosts.size(); ++i)
        {
            const sim::host_entry& host = scenario.hosts[i];
            const QString base = index_path("hosts", i);
            const QString section = QStringLiteral("Host %1").arg(i + 1);
            {
                field f{ .path = base + QStringLiteral(".id"),
                         .section = section,
                         .label = QStringLiteral("Id"),
                         .value = q(host.id),
                         .hint = QStringLiteral("A-Z, a-z, 0-9, _ and -"),
                         .item = static_cast<int>(i) };
                f.check = [](const QString& text)
                {
                    return sim::is_valid_run_id(utf8(text)) ? QString{} :
                                                              QStringLiteral("use only A-Z, a-z, 0-9, _ and -");
                };
                f.make = [&document, h, i](const QString& text)
                {
                    return setter<std::string>(
                        QStringLiteral("Host Id"),
                        [&document, i](std::string v) -> result<std::string>
                        {
                            result<sim::host_rename> renamed = document.set_host_id(i, std::move(v));
                            if (!renamed)
                            {
                                return std::unexpected{ std::move(renamed.error()) };
                            }
                            return std::move(renamed->previous);
                        },
                        utf8(text),
                        h());
                };
                out.push_back(std::move(f));
            }
            out.push_back(read_only(
                base + QStringLiteral(".setup"),
                section,
                QStringLiteral("Host setup"),
                q(host.setup.path),
                host.setup.hash ? QStringLiteral("hash ") + q(sim::format_hash(*host.setup.hash)) :
                                  QStringLiteral("not pinned yet")));
            {
                field f{ .path = base + QStringLiteral(".spawn"),
                         .section = section,
                         .label = QStringLiteral("Spawn"),
                         .kind = QStringLiteral("choice"),
                         .value = q(host.spawn),
                         .options = spawn_names };
                f.make = [&document, h, i](const QString& text)
                {
                    return setter<std::string>(
                        QStringLiteral("Spawn"),
                        [&document, i](std::string v) { return document.set_host_spawn(i, std::move(v)); },
                        utf8(text),
                        h());
                };
                out.push_back(std::move(f));
            }
            {
                field f{ .path = base + QStringLiteral(".route"),
                         .section = section,
                         .label = QStringLiteral("Route"),
                         .kind = QStringLiteral("choice"),
                         .value = host.route ? q(*host.route) : QString{},
                         .options = route_names,
                         .hint = QStringLiteral("empty: none") };
                f.make = [&document, h, i](const QString& text)
                {
                    std::optional<std::string> value;
                    if (!text.trimmed().isEmpty())
                    {
                        value = trimmed(text);
                    }
                    return setter<std::optional<std::string>>(
                        QStringLiteral("Route"),
                        [&document, i](std::optional<std::string> v)
                        { return document.set_host_route(i, std::move(v)); },
                        std::move(value),
                        h());
                };
                out.push_back(std::move(f));
            }
            {
                field f{ .path = base + QStringLiteral(".visibility_group"),
                         .section = section,
                         .label = QStringLiteral("Visibility group"),
                         .value = q(host.visibility_group) };
                f.make = [&document, h, i](const QString& text)
                {
                    return setter<std::string>(
                        QStringLiteral("Visibility Group"),
                        [&document, i](std::string v) { return document.set_host_visibility_group(i, std::move(v)); },
                        utf8(text),
                        h());
                };
                out.push_back(std::move(f));
            }
        }

        // Visualization: presentation edits, in every state
        const QString visualization = QStringLiteral("Visualization");
        const sim::visualization_settings& v = scenario.visualization;
        {
            field f{ .path = QStringLiteral("visualization.lidar.color_mode"),
                     .section = visualization,
                     .label = QStringLiteral("Lidar colour"),
                     .kind = QStringLiteral("choice"),
                     .value = q(sim::to_string(v.lidar.color_mode)),
                     .options = enum_names(
                         { sim::lidar_color_mode::intensity,
                           sim::lidar_color_mode::height,
                           sim::lidar_color_mode::ring,
                           sim::lidar_color_mode::label,
                           sim::lidar_color_mode::uniform }),
                     .presentation = true };
            f.check = [](const QString& text)
            {
                return sim::from_string<sim::lidar_color_mode>(utf8(text)) ? QString{} :
                                                                             QStringLiteral("not a colour mode");
            };
            f.make = [&document, h](const QString& text)
            {
                return setter<sim::lidar_color_mode>(
                    QStringLiteral("Lidar Colour"),
                    [&document](sim::lidar_color_mode m) { return document.set_lidar_color_mode(m); },
                    *sim::from_string<sim::lidar_color_mode>(utf8(text)),
                    h());
            };
            out.push_back(std::move(f));
        }
        {
            field f{ .path = QStringLiteral("visualization.lidar.point_size"),
                     .section = visualization,
                     .label = QStringLiteral("Lidar point size"),
                     .value = q(sim::format_distance(v.lidar.point_size)),
                     .hint = QStringLiteral("metres: 0.05m"),
                     .presentation = true };
            f.check = [](const QString& text)
            {
                const auto parsed = sim::parse_distance(trimmed(text));
                return parsed ? QString{} : q(parsed.error().message);
            };
            f.make = [&document, h](const QString& text)
            {
                return setter<double>(
                    QStringLiteral("Lidar Point Size"),
                    [&document](double m) { return document.set_lidar_point_size(m); },
                    *sim::parse_distance(trimmed(text)),
                    h());
            };
            out.push_back(std::move(f));
        }
        {
            using sun_value = std::variant<sim::world_sun, sim::sun_override>;
            field f{ .path = QStringLiteral("visualization.environment.sun"),
                     .section = visualization,
                     .label = QStringLiteral("Sun"),
                     .value = sun_text(v.environment.sun),
                     .hint = QStringLiteral(
                         "world, or azimuth, elevation, illuminance: 120deg, 35deg, 80000 (at the next start)"),
                     .presentation = true };
            f.check = [](const QString& text)
            { return parse_sun(text) ? QString{} : QStringLiteral("world, or azimuth, elevation, lux"); };
            f.make = [&document, h](const QString& text)
            {
                return setter<sun_value>(
                    QStringLiteral("Sun"),
                    [&document](sun_value s) { return document.set_sun(s); },
                    *parse_sun(text),
                    h());
            };
            out.push_back(std::move(f));
        }
        text_field(
            QStringLiteral("visualization.environment.sky"),
            visualization,
            QStringLiteral("Sky"),
            v.environment.sky,
            [&document](std::string s) { return document.set_sky(std::move(s)); });
        out.back().presentation = true;
        {
            field f{ .path = QStringLiteral("visualization.camera.mode"),
                     .section = visualization,
                     .label = QStringLiteral("Camera"),
                     .kind = QStringLiteral("choice"),
                     .value = q(sim::to_string(v.camera.mode)),
                     .options = enum_names({ sim::camera_mode::follow, sim::camera_mode::free_fly }),
                     .presentation = true };
            f.check = [](const QString& text)
            {
                return sim::from_string<sim::camera_mode>(utf8(text)) ? QString{} :
                                                                        QStringLiteral("follow or free_fly");
            };
            f.make = [&document, h](const QString& text)
            {
                return setter<sim::camera_mode>(
                    QStringLiteral("Camera"),
                    [&document](sim::camera_mode m) { return document.set_camera_mode(m); },
                    *sim::from_string<sim::camera_mode>(utf8(text)),
                    h());
            };
            out.push_back(std::move(f));
        }
        {
            using pause_value = std::optional<std::vector<std::string>>;
            field f{ .path = QStringLiteral("visualization.pause_on"),
                     .section = visualization,
                     .label = QStringLiteral("Pause on"),
                     .value =
                         v.pause_on ? (v.pause_on->empty() ? QStringLiteral("none") : join(*v.pause_on)) : QString{},
                     .hint = QStringLiteral("marker kinds, comma separated; none; empty: workbench.yaml's"),
                     .presentation = true };
            f.make = [&document, h](const QString& text)
            {
                pause_value value;
                if (text.trimmed() == QStringLiteral("none"))
                {
                    value = std::vector<std::string>{};
                }
                else if (!text.trimmed().isEmpty())
                {
                    value = split_names(text);
                }
                return setter<pause_value>(
                    QStringLiteral("Pause On"),
                    [&document](pause_value p) { return document.set_pause_on(std::move(p)); },
                    std::move(value),
                    h());
            };
            out.push_back(std::move(f));
        }
        return out;
    }

    std::vector<run_editor_model::field> run_editor_model::build_world()
    {
        std::vector<field> out;
        sim::run_document& document = files_.document();
        const sim::run_files& run = document.files();
        const QString general = QStringLiteral("World setup");
        if (!run.world_file || !run.world_file->parsed.value)
        {
            out.push_back(read_only(
                {},
                general,
                QStringLiteral("World setup"),
                QStringLiteral("The world setup wasn't read or didn't parse: see Problems")));
            return out;
        }
        const sim::world_setup& world = *run.world_file->parsed.value;
        const auto h = [this]() { return hooks(); };
        const sim::catalogue_world* offered =
            files_.world_catalogue() ? files_.world_catalogue()->find_world(world.world.id) : nullptr;

        {
            field f{ .path = QStringLiteral("world.name"),
                     .section = general,
                     .label = QStringLiteral("Name"),
                     .value = q(world.name) };
            f.make = [&document, h](const QString& text)
            {
                return setter<std::string>(
                    QStringLiteral("Name"),
                    [&document](std::string v) { return document.set_world_setup_name(std::move(v)); },
                    utf8(text),
                    h());
            };
            out.push_back(std::move(f));
        }
        {
            QStringList ids;
            if (files_.world_catalogue())
            {
                for (const sim::catalogue_world& entry : files_.world_catalogue()->worlds)
                {
                    ids.push_back(q(entry.id));
                }
            }
            field f{ .path = QStringLiteral("world.world.id"),
                     .section = general,
                     .label = QStringLiteral("World"),
                     .kind = QStringLiteral("choice"),
                     .value = q(world.world.id),
                     .options = ids,
                     .hint = offered != nullptr ? q(offered->name) : QString{} };
            const sim::pinned_world current = world.world;
            f.make = [&document, h, current](const QString& text)
            {
                sim::pinned_world value = current;
                value.id = trimmed(text);
                return setter<sim::pinned_world>(
                    QStringLiteral("World"),
                    [&document](sim::pinned_world v) { return document.set_pinned_world(std::move(v)); },
                    std::move(value),
                    h());
            };
            out.push_back(std::move(f));
        }
        {
            field f{ .path = QStringLiteral("world.world.manifest_hash"),
                     .section = general,
                     .label = QStringLiteral("Manifest hash"),
                     .value = world.world.manifest_hash ? q(sim::format_hash(*world.world.manifest_hash)) : QString{},
                     .hint = offered != nullptr && offered->manifest_hash ?
                                 QStringLiteral("the World's: ") + q(sim::format_hash(*offered->manifest_hash)) :
                                 QStringLiteral("16 hex digits; empty: not pinned") };
            f.check = [](const QString& text)
            {
                if (text.trimmed().isEmpty())
                {
                    return QString{};
                }
                const auto parsed = sim::parse_hash(trimmed(text));
                return parsed ? QString{} : q(parsed.error().message);
            };
            const sim::pinned_world current = world.world;
            f.make = [&document, h, current](const QString& text)
            {
                sim::pinned_world value = current;
                value.manifest_hash.reset();
                if (!text.trimmed().isEmpty())
                {
                    value.manifest_hash = *sim::parse_hash(trimmed(text));
                }
                return setter<sim::pinned_world>(
                    QStringLiteral("Manifest Hash"),
                    [&document](sim::pinned_world v) { return document.set_pinned_world(std::move(v)); },
                    std::move(value),
                    h());
            };
            out.push_back(std::move(f));
        }

        // The window
        const QString window_section = QStringLiteral("Window");
        using window_value = std::variant<sim::frame_window, sim::time_window>;
        if (const auto* frames = std::get_if<sim::frame_window>(&world.window))
        {
            const std::optional<std::uint64_t> frame_count = offered != nullptr ? offered->frame_count : std::nullopt;
            const sim::recorded_time_range recorded =
                offered != nullptr ? offered->recorded_time : sim::recorded_time_range{};
            // A frame, or seconds rounded to the nearest frame
            const auto parse = [frame_count, recorded](const QString& text) -> result<std::uint64_t>
            {
                if (const auto frame = parse_integer<std::uint64_t>(text))
                {
                    return *frame;
                }
                const auto time = sim::parse_duration(trimmed(text));
                if (!time)
                {
                    return std::unexpected{ make_error(
                        generic_error_kind::invalid_configuration, "a frame, or a time such as 12.5s") };
                }
                if (!frame_count)
                {
                    return std::unexpected{ make_error(
                        generic_error_kind::invalid_configuration, "the World reports no frame count: enter a frame") };
                }
                return sim::nearest_frame_for_time(recorded, *frame_count, *time);
            };
            const auto hint = [frame_count, recorded](const std::uint64_t frame)
            {
                if (!frame_count)
                {
                    return QStringLiteral("frames; seconds once the World reports a frame count");
                }
                const auto time = sim::approximate_time_of_frame(recorded, *frame_count, frame);
                return q(
                    std::format(
                        "≈ {:.2f} s of {:.2f} s",
                        std::chrono::duration<double>(time).count(),
                        std::chrono::duration<double>(recorded.length()).count()));
            };
            for (const bool start : { true, false })
            {
                const std::uint64_t value = start ? frames->start : frames->end;
                field f{ .path = start ? QStringLiteral("world.window.frames.start") :
                                         QStringLiteral("world.window.frames.end"),
                         .section = window_section,
                         .label = start ? QStringLiteral("Start frame") : QStringLiteral("End frame"),
                         .kind = QStringLiteral("frame"),
                         .value = QString::number(value),
                         .hint = hint(value) };
                f.check = [parse](const QString& text)
                {
                    const auto parsed = parse(text);
                    return parsed ? QString{} : q(parsed.error().message);
                };
                const sim::frame_window current = *frames;
                f.make = [&document, h, parse, current, start](const QString& text)
                {
                    sim::frame_window value = current;
                    (start ? value.start : value.end) = *parse(text);
                    return setter<window_value>(
                        start ? QStringLiteral("Start Frame") : QStringLiteral("End Frame"),
                        [&document](window_value w) { return document.set_window(w); },
                        value,
                        h());
                };
                out.push_back(std::move(f));
            }
        }
        else
        {
            const sim::time_window current = std::get<sim::time_window>(world.window);
            for (const bool start : { true, false })
            {
                field f{ .path = start ? QStringLiteral("world.window.start") : QStringLiteral("world.window.end"),
                         .section = window_section,
                         .label = start ? QStringLiteral("Start") : QStringLiteral("End"),
                         .value = q(sim::format_duration(start ? current.start : current.end)) };
                f.check = duration_check;
                f.make = [&document, h, current, start](const QString& text)
                {
                    sim::time_window value = current;
                    (start ? value.start : value.end) = *sim::parse_duration(trimmed(text));
                    return setter<window_value>(
                        start ? QStringLiteral("Window Start") : QStringLiteral("Window End"),
                        [&document](window_value w) { return document.set_window(w); },
                        value,
                        h());
                };
                out.push_back(std::move(f));
            }
        }

        // Actors and the run frame
        const QString actors = QStringLiteral("Actors");
        {
            field f{ .path = QStringLiteral("world.actors.recorded"),
                     .section = actors,
                     .label = QStringLiteral("Recorded actors"),
                     .kind = QStringLiteral("boolean"),
                     .value = world.actors.recorded ? QStringLiteral("true") : QStringLiteral("false") };
            f.make = [&document, h](const QString& text)
            {
                return setter<bool>(
                    QStringLiteral("Recorded Actors"),
                    [&document](bool b) { return document.set_recorded_actors(b); },
                    text == QStringLiteral("true"),
                    h());
            };
            out.push_back(std::move(f));
        }
        {
            field f{ .path = QStringLiteral("world.actors.stationary"),
                     .section = actors,
                     .label = QStringLiteral("Stationary actors"),
                     .kind = QStringLiteral("choice"),
                     .value = q(sim::to_string(world.actors.stationary)),
                     .options = enum_names({ sim::stationary_actors::keep, sim::stationary_actors::remove }) };
            f.check = [](const QString& text)
            {
                return sim::from_string<sim::stationary_actors>(utf8(text)) ? QString{} :
                                                                              QStringLiteral("keep or remove");
            };
            f.make = [&document, h](const QString& text)
            {
                return setter<sim::stationary_actors>(
                    QStringLiteral("Stationary Actors"),
                    [&document](sim::stationary_actors s) { return document.set_stationary_actors(s); },
                    *sim::from_string<sim::stationary_actors>(utf8(text)),
                    h());
            };
            out.push_back(std::move(f));
        }
        for (std::size_t i = 0; i < world.actors.added.size(); ++i)
        {
            const sim::added_actor& actor = world.actors.added[i];
            out.push_back(read_only(
                index_path("world.actors.added", i),
                actors,
                QStringLiteral("Added actor %1").arg(i + 1),
                q(actor.class_name) + QStringLiteral(" at ") + pose_text(actor.pose)));
        }
        const QString frame_section = QStringLiteral("Run frame");
        {
            using anchor_value = std::variant<sim::automatic, sim::cell_xyz>;
            const auto* cell = std::get_if<sim::cell_xyz>(&world.run_anchor);
            field f{ .path = QStringLiteral("world.run_anchor"),
                     .section = frame_section,
                     .label = QStringLiteral("Run anchor"),
                     .value = cell != nullptr ? q(sim::format_cell_id(*cell)) : QStringLiteral("auto"),
                     .hint = QStringLiteral("auto (the first spawn's cell), or z/x/y") };
            const auto parse = [](const QString& text) -> std::optional<anchor_value>
            {
                if (text.trimmed() == QStringLiteral("auto"))
                {
                    return sim::automatic{};
                }
                if (auto parsed = sim::parse_cell_id(trimmed(text)))
                {
                    return *parsed;
                }
                return std::nullopt;
            };
            f.check = [parse](const QString& text)
            { return parse(text) ? QString{} : QStringLiteral("auto, or z/x/y"); };
            f.make = [&document, h, parse](const QString& text)
            {
                return setter<anchor_value>(
                    QStringLiteral("Run Anchor"),
                    [&document](anchor_value a) { return document.set_run_anchor(a); },
                    *parse(text),
                    h());
            };
            out.push_back(std::move(f));
        }
        {
            using radius_value = std::variant<sim::automatic, double>;
            const auto* radius = std::get_if<double>(&world.active_radius);
            field f{ .path = QStringLiteral("world.active_radius"),
                     .section = frame_section,
                     .label = QStringLiteral("Active radius"),
                     .value = radius != nullptr ? q(sim::format_distance(*radius)) : QStringLiteral("auto"),
                     .hint = QStringLiteral("auto, or metres: 500m") };
            const auto parse = [](const QString& text) -> std::optional<radius_value>
            {
                if (text.trimmed() == QStringLiteral("auto"))
                {
                    return sim::automatic{};
                }
                if (auto parsed = sim::parse_distance(trimmed(text)))
                {
                    return *parsed;
                }
                return std::nullopt;
            };
            f.check = [parse](const QString& text)
            { return parse(text) ? QString{} : QStringLiteral("auto, or metres"); };
            f.make = [&document, h, parse](const QString& text)
            {
                return setter<radius_value>(
                    QStringLiteral("Active Radius"),
                    [&document](radius_value r) { return document.set_active_radius(r); },
                    *parse(text),
                    h());
            };
            out.push_back(std::move(f));
        }

        // Routes
        QStringList route_names;
        if (offered != nullptr)
        {
            for (const std::string& name : offered->routes)
            {
                route_names.push_back(q(name));
            }
        }
        for (std::size_t i = 0; i < world.routes.size(); ++i)
        {
            const sim::route_definition& route = world.routes[i];
            const QString name = q(sim::route_name(route));
            if (!route_names.contains(name))
            {
                route_names.push_back(name);
            }
            const auto* drawn = std::get_if<sim::drawn_route>(&route);
            out.push_back(read_only(
                index_path("world.routes", i) + QStringLiteral(".name"),
                QStringLiteral("Routes"),
                QStringLiteral("Route %1").arg(i + 1),
                name,
                drawn != nullptr ? QStringLiteral("drawn, %1 points").arg(drawn->points.size()) :
                                   QStringLiteral("from the world asset pack")));
        }

        // Spawns
        for (std::size_t i = 0; i < world.spawns.size(); ++i)
        {
            const sim::spawn_point& spawn = world.spawns[i];
            const QString base = index_path("world.spawns", i);
            const QString section = QStringLiteral("Spawn %1").arg(i + 1);
            {
                field f{ .path = base + QStringLiteral(".name"),
                         .section = section,
                         .label = QStringLiteral("Name"),
                         .value = q(spawn.name),
                         .item = static_cast<int>(i) };
                f.make = [&document, h, i](const QString& text)
                {
                    return setter<std::string>(
                        QStringLiteral("Spawn Name"),
                        [&document, i](std::string v) { return document.set_spawn_name(i, std::move(v)); },
                        utf8(text),
                        h());
                };
                out.push_back(std::move(f));
            }
            using placement = std::variant<sim::route_spawn, sim::pose_spawn>;
            if (const auto* on_route = std::get_if<sim::route_spawn>(&spawn.placement))
            {
                const sim::route_spawn current = *on_route;
                field route{ .path = base + QStringLiteral(".on_route"),
                             .section = section,
                             .label = QStringLiteral("On route"),
                             .kind = QStringLiteral("choice"),
                             .value = q(current.route),
                             .options = route_names,
                             .item = static_cast<int>(i) };
                route.make = [&document, h, i, current](const QString& text)
                {
                    sim::route_spawn value = current;
                    value.route = trimmed(text);
                    return setter<placement>(
                        QStringLiteral("Spawn Route"),
                        [&document, i](placement p) { return document.set_spawn_placement(i, std::move(p)); },
                        placement{ value },
                        h());
                };
                out.push_back(std::move(route));
                field at{ .path = base + QStringLiteral(".at"),
                          .section = section,
                          .label = QStringLiteral("At"),
                          .value = q(sim::format_distance(current.at)),
                          .hint = QStringLiteral("metres along the route"),
                          .item = static_cast<int>(i) };
                at.check = [](const QString& text)
                {
                    const auto parsed = sim::parse_distance(trimmed(text));
                    return parsed ? QString{} : q(parsed.error().message);
                };
                at.make = [&document, h, i, current](const QString& text)
                {
                    sim::route_spawn value = current;
                    value.at = *sim::parse_distance(trimmed(text));
                    return setter<placement>(
                        QStringLiteral("Spawn Distance"),
                        [&document, i](placement p) { return document.set_spawn_placement(i, std::move(p)); },
                        placement{ value },
                        h());
                };
                out.push_back(std::move(at));
            }
            const auto* pose = std::get_if<sim::pose_spawn>(&spawn.placement);
            field f{ .path = base + QStringLiteral(".pose"),
                     .section = section,
                     .label = QStringLiteral("Pose"),
                     .kind = QStringLiteral("pose"),
                     .value = pose != nullptr ? pose_text(pose->pose) : QString{},
                     .hint = pose != nullptr ?
                                 QStringLiteral("x, y[, z], yaw in the run frame; Pick to click it") :
                                 QStringLiteral("x, y[, z], yaw: makes it a pose spawn; Pick to click it"),
                     .item = static_cast<int>(i) };
            f.check = [](const QString& text)
            { return parse_pose(text) ? QString{} : QStringLiteral("x, y, yaw or x, y, z, yaw: 12.5, -3, 90deg"); };
            f.make = [&document, h, i](const QString& text)
            {
                return setter<placement>(
                    QStringLiteral("Spawn Pose"),
                    [&document, i](placement p) { return document.set_spawn_placement(i, std::move(p)); },
                    placement{ sim::pose_spawn{ *parse_pose(text) } },
                    h());
            };
            out.push_back(std::move(f));
        }
        return out;
    }

    std::vector<run_editor_model::field> run_editor_model::build_host_setup(const std::size_t host)
    {
        std::vector<field> out;
        sim::run_document& document = files_.document();
        const sim::run_files& run = document.files();
        if (host >= run.hosts.size() || !run.hosts[host].setup.parsed.value)
        {
            out.push_back(read_only(
                {},
                QStringLiteral("Host setup"),
                QStringLiteral("Host setup"),
                QStringLiteral("The host setup wasn't read or didn't parse: see Problems")));
            return out;
        }
        const sim::host_setup& setup = *run.hosts[host].setup.parsed.value;
        const std::string role = run.hosts[host].id.empty() ? std::string{ "host" } : run.hosts[host].id;
        const QString base = q(role);
        const auto h = [this]() { return hooks(); };
        const sim::host_catalogue* catalogue =
            host < files_.host_catalogues().size() ? &files_.host_catalogues()[host] : nullptr;
        const sim::world_catalogue* world = files_.world_catalogue() ? &*files_.world_catalogue() : nullptr;

        // A parameter form, then the raw block
        const auto parameter_rows = [&](const QString& section,
                                        const QString& path,
                                        const sim::parameter_schema* schema,
                                        const std::string& schema_error,
                                        const std::string& block,
                                        std::function<result<std::string>(std::string)> set_block,
                                        const QString& what)
        {
            if (schema != nullptr && schema_error.empty())
            {
                std::vector<std::pair<std::string, const sim::parameter_field*>> leaves;
                leaf_fields(schema->fields, {}, leaves);
                for (const auto& [field_path, schema_field] : leaves)
                {
                    const sim::parameter_field parameter = *schema_field;
                    field f{ .path = path + QLatin1Char('.') + q(field_path),
                             .section = section,
                             .label = q(field_path),
                             .value = q(parameter_value_at(block, field_path)),
                             .hint = parameter_hint(parameter) };
                    if (parameter.type == sim::parameter_type::boolean)
                    {
                        f.kind = QStringLiteral("boolean");
                        if (f.value.isEmpty() && parameter.default_value)
                        {
                            f.value = q(sim::to_yaml(*parameter.default_value));
                        }
                    }
                    else if (parameter.type == sim::parameter_type::enumeration)
                    {
                        f.kind = QStringLiteral("choice");
                        for (const std::string& value : parameter.values)
                        {
                            f.options.push_back(q(value));
                        }
                    }
                    f.check = [parameter](const QString& text)
                    {
                        if (text.trimmed().isEmpty())
                        {
                            return QString{}; // the default
                        }
                        const auto checked = sim::validate_value(parameter, trimmed(text));
                        return checked ? QString{} : q(checked.error().message);
                    };
                    f.make = [this, block, field_path, set_block, what, h](
                                 const QString& text) -> std::unique_ptr<QUndoCommand>
                    {
                        result<std::string> changed = set_parameter_value(block, field_path, trimmed(text));
                        if (!changed)
                        {
                            set_message(q(changed.error().message));
                            return nullptr;
                        }
                        return setter<std::string>(what, set_block, std::move(*changed), h());
                    };
                    out.push_back(std::move(f));
                }
            }
            field raw{ .path = path,
                       .section = section,
                       .label = QStringLiteral("Parameters (YAML)"),
                       .kind = QStringLiteral("multiline"),
                       .value = q(block),
                       .hint = schema_error.empty() ? QString{} :
                                                      QStringLiteral("the schema didn't parse: ") + q(schema_error) };
            raw.make = [set_block, what, h](const QString& text)
            { return setter<std::string>(what, set_block, utf8(text), h()); };
            out.push_back(std::move(raw));
        };

        const QString general = QStringLiteral("Host setup");
        {
            field f{ .path = base + QStringLiteral(".name"),
                     .section = general,
                     .label = QStringLiteral("Name"),
                     .value = q(setup.name) };
            f.make = [&document, h, host](const QString& text)
            {
                return setter<std::string>(
                    QStringLiteral("Host Setup Name"),
                    [&document, host](std::string v) { return document.set_host_setup_name(host, std::move(v)); },
                    utf8(text),
                    h());
            };
            out.push_back(std::move(f));
        }
        out.push_back(read_only(
            base + QStringLiteral(".vehicle.contact_mesh"),
            general,
            QStringLiteral("Contact mesh"),
            q(setup.vehicle.contact_mesh.path)));
        if (setup.vehicle.display_model)
        {
            out.push_back(read_only(
                base + QStringLiteral(".vehicle.display_model"),
                general,
                QStringLiteral("Display model"),
                q(setup.vehicle.display_model->path)));
        }

        // The driving model
        const QString model_section = QStringLiteral("Driving model");
        {
            QStringList names;
            if (catalogue != nullptr)
            {
                for (const sim::catalogue_model& model : catalogue->models)
                {
                    names.push_back(q(model.name));
                }
            }
            const sim::catalogue_model* model =
                catalogue != nullptr ? catalogue->find_model(setup.model.name) : nullptr;
            field f{ .path = base + QStringLiteral(".model.name"),
                     .section = model_section,
                     .label = QStringLiteral("Model"),
                     .kind = QStringLiteral("choice"),
                     .value = q(setup.model.name),
                     .options = names,
                     .hint =
                         model != nullptr ? q(std::format("{} {}", model->version, model->description)) : QString{} };
            f.make = [&document, h, host](const QString& text)
            {
                return setter<std::string>(
                    QStringLiteral("Model"),
                    [&document, host](std::string v) { return document.set_model_name(host, std::move(v)); },
                    trimmed(text),
                    h());
            };
            out.push_back(std::move(f));
            parameter_rows(
                model_section,
                base + QStringLiteral(".model.parameters"),
                model != nullptr ? &model->schema : nullptr,
                model != nullptr ? model->schema_error : std::string{},
                setup.model.parameters,
                [&document, host](std::string v) { return document.set_model_parameters(host, std::move(v)); },
                QStringLiteral("Model Parameters"));
        }

        // Privileged requests and the actuation delay
        const QString privileged = QStringLiteral("Privileged requests");
        for (const bool objects : { true, false })
        {
            const bool value = objects ? setup.privileged.ideal_objects : setup.privileged.world_geometry;
            field f{ .path = base + (objects ? QStringLiteral(".privileged.ideal_objects") :
                                               QStringLiteral(".privileged.world_geometry")),
                     .section = privileged,
                     .label = objects ? QStringLiteral("Ideal objects") : QStringLiteral("World geometry"),
                     .kind = QStringLiteral("boolean"),
                     .value = value ? QStringLiteral("true") : QStringLiteral("false") };
            f.make = [&document, h, host, objects](const QString& text)
            {
                return setter<bool>(
                    objects ? QStringLiteral("Ideal Objects") : QStringLiteral("World Geometry"),
                    [&document, host, objects](bool b)
                    {
                        return objects ? document.set_ideal_objects_allowed(host, b) :
                                         document.set_world_geometry_allowed(host, b);
                    },
                    text == QStringLiteral("true"),
                    h());
            };
            out.push_back(std::move(f));
        }
        {
            field f{ .path = base + QStringLiteral(".actuation_delay"),
                     .section = privileged,
                     .label = QStringLiteral("Actuation delay"),
                     .kind = QStringLiteral("integer"),
                     .value = QString::number(setup.actuation_delay),
                     .hint = QStringLiteral("whole steps") };
            f.check = [](const QString& text)
            { return parse_integer<std::uint32_t>(text) ? QString{} : invalid_integer; };
            f.make = [&document, h, host](const QString& text)
            {
                return setter<std::uint32_t>(
                    QStringLiteral("Actuation Delay"),
                    [&document, host](std::uint32_t d) { return document.set_actuation_delay(host, d); },
                    *parse_integer<std::uint32_t>(text),
                    h());
            };
            out.push_back(std::move(f));
        }

        // Sensors
        for (std::size_t j = 0; j < setup.sensors.size(); ++j)
        {
            const sim::sensor_entry& sensor = setup.sensors[j];
            const QString path = base + QStringLiteral(".sensors[%1]").arg(j);
            const QString section = QStringLiteral("Sensor %1: %2").arg(j + 1).arg(q(sensor.name));
            const int item = static_cast<int>(j);
            {
                field f{ .path = path + QStringLiteral(".name"),
                         .section = section,
                         .label = QStringLiteral("Name"),
                         .value = q(sensor.name),
                         .item = item };
                f.make = [&document, h, host, j](const QString& text)
                {
                    return setter<std::string>(
                        QStringLiteral("Sensor Name"),
                        [&document, host, j](std::string v) { return document.set_sensor_name(host, j, std::move(v)); },
                        utf8(text),
                        h());
                };
                out.push_back(std::move(f));
            }
            {
                field f{ .path = path + QStringLiteral(".kind"),
                         .section = section,
                         .label = QStringLiteral("Kind"),
                         .kind = QStringLiteral("choice"),
                         .value = q(sim::to_string(sensor.kind)),
                         .options = enum_names(
                             { sim::sensor_kind::camera, sim::sensor_kind::lidar, sim::sensor_kind::gnss_imu }),
                         .item = item };
                f.check = [](const QString& text)
                {
                    return sim::from_string<sim::sensor_kind>(utf8(text)) ? QString{} :
                                                                            QStringLiteral("camera, lidar or gnss_imu");
                };
                f.make = [&document, h, host, j](const QString& text)
                {
                    return setter<sim::sensor_kind>(
                        QStringLiteral("Sensor Kind"),
                        [&document, host, j](sim::sensor_kind k) { return document.set_sensor_kind(host, j, k); },
                        *sim::from_string<sim::sensor_kind>(utf8(text)),
                        h());
                };
                out.push_back(std::move(f));
            }
            const sim::catalogue_sensor_model* model =
                world != nullptr ? world->find_sensor_model(sensor.model) : nullptr;
            {
                QStringList names;
                if (world != nullptr)
                {
                    for (const sim::catalogue_sensor_model& entry : world->sensor_models)
                    {
                        if (entry.kind == sensor.kind)
                        {
                            names.push_back(q(entry.name));
                        }
                    }
                }
                field f{ .path = path + QStringLiteral(".model"),
                         .section = section,
                         .label = QStringLiteral("Model"),
                         .kind = QStringLiteral("choice"),
                         .value = q(sensor.model),
                         .options = names,
                         .hint = model != nullptr ?
                                     q(std::format("{}{}", model->version, model->privileged ? ", privileged" : "")) :
                                     QString{},
                         .item = item };
                f.make = [&document, h, host, j](const QString& text)
                {
                    return setter<std::string>(
                        QStringLiteral("Sensor Model"),
                        [&document, host, j](std::string v)
                        { return document.set_sensor_model(host, j, std::move(v)); },
                        trimmed(text),
                        h());
                };
                out.push_back(std::move(f));
            }
            {
                field f{ .path = path + QStringLiteral(".mount"),
                         .section = section,
                         .label = QStringLiteral("Mount"),
                         .value = mount_text(sensor.mount),
                         .hint = QStringLiteral("x, y, z, roll, pitch, yaw"),
                         .item = item };
                f.check = [](const QString& text)
                {
                    return parse_mount(text) ? QString{} :
                                               QStringLiteral("x, y, z, roll, pitch, yaw: 1.5, 0, 1.8, 0, 0, 0");
                };
                f.make = [&document, h, host, j](const QString& text)
                {
                    return setter<sim::mount_pose>(
                        QStringLiteral("Sensor Mount"),
                        [&document, host, j](sim::mount_pose m) { return document.set_sensor_mount(host, j, m); },
                        *parse_mount(text),
                        h());
                };
                out.push_back(std::move(f));
            }
            {
                field f{ .path = path + QStringLiteral(".rate_hz"),
                         .section = section,
                         .label = QStringLiteral("Rate"),
                         .kind = QStringLiteral("number"),
                         .value = sensor.rate_hz ? number_text(*sensor.rate_hz) : QString{},
                         .hint = model != nullptr ?
                                     QStringLiteral("Hz; empty: the model's %1 Hz").arg(model->default_rate_hz) :
                                     QStringLiteral("Hz; empty: the model's default"),
                         .item = item };
                f.check = [](const QString& text)
                { return text.trimmed().isEmpty() || parse_number(text) ? QString{} : invalid_number; };
                f.make = [&document, h, host, j](const QString& text)
                {
                    std::optional<double> value;
                    if (!text.trimmed().isEmpty())
                    {
                        value = *parse_number(text);
                    }
                    return setter<std::optional<double>>(
                        QStringLiteral("Sensor Rate"),
                        [&document, host, j](std::optional<double> r) { return document.set_sensor_rate(host, j, r); },
                        value,
                        h());
                };
                out.push_back(std::move(f));
            }
            {
                field f{ .path = path + QStringLiteral(".phase_ns"),
                         .section = section,
                         .label = QStringLiteral("Phase"),
                         .value = q(sim::format_duration(sensor.phase)),
                         .item = item };
                f.check = duration_check;
                f.make = [&document, h, host, j](const QString& text)
                {
                    return setter<sim::simulation_duration>(
                        QStringLiteral("Sensor Phase"),
                        [&document, host, j](sim::simulation_duration p)
                        { return document.set_sensor_phase(host, j, p); },
                        *sim::parse_duration(trimmed(text)),
                        h());
                };
                out.push_back(std::move(f));
            }
            parameter_rows(
                section,
                path + QStringLiteral(".parameters"),
                model != nullptr ? &model->schema : nullptr,
                model != nullptr ? model->schema_error : std::string{},
                sensor.parameters,
                [&document, host, j](std::string v) { return document.set_sensor_parameters(host, j, std::move(v)); },
                QStringLiteral("Sensor Parameters"));
        }
        return out;
    }

    // ---- Adding and removing

    namespace
    {
        // A host's first redo makes it from its entry (the host setup shared or new); later ones put back what the
        // undo took out
        class add_host_command final : public QUndoCommand
        {
        public:
            add_host_command(
                sim::run_document& document,
                const std::size_t index,
                sim::host_entry entry,
                commands::command_hooks hooks) :
                QUndoCommand{ QStringLiteral("Add Host") },
                document_{ document },
                index_{ index },
                entry_{ std::move(entry) },
                hooks_{ std::move(hooks) }
            {}

            void redo() override
            {
                result<void> added =
                    removed_ ? document_.add_host(index_, std::move(*removed_)) : document_.add_host(index_, entry_);
                removed_.reset();
                finish(added);
            }

            void undo() override
            {
                result<sim::document_host> removed = document_.remove_host(index_);
                if (!removed)
                {
                    finish(std::unexpected{ std::move(removed.error()) });
                    return;
                }
                removed_ = std::move(*removed);
                finish({});
            }

        private:
            void finish(const result<void>& done)
            {
                if (!done)
                {
                    setObsolete(true);
                    if (hooks_.failed)
                    {
                        hooks_.failed(done.error());
                    }
                    return;
                }
                if (hooks_.applied)
                {
                    hooks_.applied();
                }
            }

            sim::run_document& document_;
            std::size_t index_;
            sim::host_entry entry_;
            std::optional<sim::document_host> removed_;
            commands::command_hooks hooks_;
        };
    } // namespace

    void run_editor_model::addHost()
    {
        if (refuse_if_running())
        {
            return;
        }
        sim::run_document& document = files_.document();
        const auto& scenario = document.files().scenario_file.parsed.value;
        if (!scenario)
        {
            return;
        }
        const std::size_t count = scenario->hosts.size();
        std::string id;
        for (std::size_t n = count + 1;; ++n)
        {
            id = std::format("host-{}", n);
            if (std::ranges::find(scenario->hosts, id, &sim::host_entry::id) == scenario->hosts.end())
            {
                break;
            }
        }
        sim::host_entry entry{ .id = id };
        if (const auto& world = document.files().world_file;
            world && world->parsed.value && !world->parsed.value->spawns.empty())
        {
            entry.spawn = world->parsed.value->spawns.front().name;
        }
        push(std::make_unique<add_host_command>(document, count, std::move(entry), hooks()));
    }

    void run_editor_model::removeHost(const int index)
    {
        if (refuse_if_running() || index < 0)
        {
            return;
        }
        sim::run_document& document = files_.document();
        push(
            std::make_unique<commands::insert_command<sim::document_host>>(
                QStringLiteral("Remove Host"),
                [&document](const std::size_t at, sim::document_host value)
                { return document.add_host(at, std::move(value)); },
                [&document](const std::size_t at) { return document.remove_host(at); },
                static_cast<std::size_t>(index),
                sim::document_host{},
                false,
                hooks()));
    }

    void run_editor_model::addSpawn()
    {
        if (refuse_if_running())
        {
            return;
        }
        sim::run_document& document = files_.document();
        const auto& world = document.files().world_file;
        if (!world || !world->parsed.value)
        {
            return;
        }
        const std::size_t count = world->parsed.value->spawns.size();
        push(
            std::make_unique<commands::insert_command<sim::spawn_point>>(
                QStringLiteral("Add Spawn"),
                [&document](const std::size_t at, sim::spawn_point value)
                { return document.add_spawn(at, std::move(value)); },
                [&document](const std::size_t at) { return document.remove_spawn(at); },
                count,
                sim::spawn_point{ .name = std::format("spawn-{}", count + 1), .placement = sim::pose_spawn{} },
                true,
                hooks()));
    }

    void run_editor_model::removeSpawn(const int index)
    {
        if (refuse_if_running() || index < 0)
        {
            return;
        }
        sim::run_document& document = files_.document();
        push(
            std::make_unique<commands::insert_command<sim::spawn_point>>(
                QStringLiteral("Remove Spawn"),
                [&document](const std::size_t at, sim::spawn_point value)
                { return document.add_spawn(at, std::move(value)); },
                [&document](const std::size_t at) { return document.remove_spawn(at); },
                static_cast<std::size_t>(index),
                sim::spawn_point{},
                false,
                hooks()));
    }

    void run_editor_model::addSensor()
    {
        if (refuse_if_running())
        {
            return;
        }
        const auto tabs = files_.document().tabs();
        if (current_tab_ < 0 || current_tab_ >= static_cast<int>(tabs.size()) ||
            tabs[static_cast<std::size_t>(current_tab_)].file.kind != sim::run_file_kind::host_setup)
        {
            return;
        }
        const std::size_t host = tabs[static_cast<std::size_t>(current_tab_)].file.host;
        sim::run_document& document = files_.document();
        const auto& setup = document.files().hosts[host].setup.parsed.value;
        if (!setup)
        {
            return;
        }
        const std::size_t count = setup->sensors.size();
        push(
            std::make_unique<commands::insert_command<sim::sensor_entry>>(
                QStringLiteral("Add Sensor"),
                [&document, host](const std::size_t at, sim::sensor_entry value)
                { return document.add_sensor(host, at, std::move(value)); },
                [&document, host](const std::size_t at) { return document.remove_sensor(host, at); },
                count,
                sim::sensor_entry{ .name = std::format("sensor-{}", count + 1), .kind = sim::sensor_kind::lidar },
                true,
                hooks()));
    }

    void run_editor_model::removeSensor(const int index)
    {
        if (refuse_if_running() || index < 0)
        {
            return;
        }
        const auto tabs = files_.document().tabs();
        if (current_tab_ < 0 || current_tab_ >= static_cast<int>(tabs.size()) ||
            tabs[static_cast<std::size_t>(current_tab_)].file.kind != sim::run_file_kind::host_setup)
        {
            return;
        }
        const std::size_t host = tabs[static_cast<std::size_t>(current_tab_)].file.host;
        sim::run_document& document = files_.document();
        push(
            std::make_unique<commands::insert_command<sim::sensor_entry>>(
                QStringLiteral("Remove Sensor"),
                [&document, host](const std::size_t at, sim::sensor_entry value)
                { return document.add_sensor(host, at, std::move(value)); },
                [&document, host](const std::size_t at) { return document.remove_sensor(host, at); },
                static_cast<std::size_t>(index),
                sim::sensor_entry{},
                false,
                hooks()));
    }

    void run_editor_model::pickSpawn(const int index)
    {
        if (index != -1 && refuse_if_running())
        {
            return;
        }
        const int value = index < -1 ? -2 : index;
        if (value != picking_spawn_)
        {
            picking_spawn_ = value;
            Q_EMIT picking_spawn_changed();
        }
    }
} // namespace avis::workbench::ui
