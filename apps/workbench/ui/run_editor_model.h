#ifndef AVIS_WORKBENCH_UI_RUN_EDITOR_MODEL_H
#define AVIS_WORKBENCH_UI_RUN_EDITOR_MODEL_H

// The run editor (docs/design/04-scenario-and-dataset.md §2.5–§2.7, 12 §6.1): the open run's files as tabs, the
// current tab's values as rows of a form, the File menu's commands, one undo stack, the changed files and the problems
// list.
//
// - Rows: one per editable value, each with the key path its diagnostics use ("simulation.timestep",
//   "world.spawns[0].name", "host-a.model.parameters.kp"), a section, a kind (text, multiline, number, integer,
//   boolean, choice, frame, pose, readonly), the value as text, the choices, and a hint (unit, range, default,
//   approximate time). check() validates as you type; setValue() pushes the row's command.
// - Choices come from the catalogues: worlds, routes and spawns from the World's (and the world setup's own), models
//   and their schemas from each host's, sensor models and their schemas from the World's. Without a bound process the
//   fields are free text.
// - Parameter forms: a model's or a sensor's schema becomes a row per field (validate_value as you type); the raw
//   YAML block is always the last row of its section, for what the schema can't express.
// - Window frames show their approximate time when the World reports a frame count, and accept seconds ("12.5s"),
//   rounded to the nearest frame.
// - Editing only while stopped: the run's rows refuse, with `message` saying why; the visualization rows are
//   presentation edits and work in every state.
// - Spawn picking: pickSpawn() arms a pick (a spawn's index, or -2 for a new spawn); the camera controller's next
//   click on the viewport casts a ray (ground_clicked), and the spawn becomes a pose spawn where it meets the ground
//   plane z = 0. The pose has no z, so the World puts it on the ground (02a §6.2).
//
// Threads: the GUI thread.

#include "simulation/run_file_model.h"
#include "ui/commands/run_commands.h"

#include "avis/simulation/diagnostic.h"

#include <Eigen/Core>
#include <QAbstractListModel>
#include <QStringList>
#include <QTimer>
#include <QUndoStack>
#include <QUrl>

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace avis::io
{
    class io_context;
} // namespace avis::io

namespace avis::workbench::simulation
{
    struct connection_state;
} // namespace avis::workbench::simulation

namespace avis::workbench::ui
{
    // The problems list (04 §2.5): local, catalogue and parameter diagnostics, then the World's and hosts' load
    // diagnostics
    class problems_model final : public QAbstractListModel
    {
        Q_OBJECT
        Q_PROPERTY(int errors READ errors NOTIFY counts_changed)
        Q_PROPERTY(int warnings READ warnings NOTIFY counts_changed)

    public:
        enum roles
        {
            severity_role = Qt::UserRole + 1, // "error", "warning"
            path_role,
            message_role,
            location_role, // "file:line:column", or empty
            tab_role, // the run editor's tab
        };

        using tab_of_path = std::function<int(const std::string&)>;

        explicit problems_model(QObject* parent = nullptr) : QAbstractListModel{ parent } {}

        void set_problems(std::vector<avis::simulation::diagnostic> problems, const tab_of_path& tab_of);

        const std::vector<avis::simulation::diagnostic>& problems() const noexcept
        {
            return problems_;
        }

        int errors() const noexcept;
        int warnings() const noexcept;

        int rowCount(const QModelIndex& parent = {}) const override;
        QVariant data(const QModelIndex& index, int role) const override;
        QHash<int, QByteArray> roleNames() const override;

    Q_SIGNALS:
        void counts_changed();

    private:
        std::vector<avis::simulation::diagnostic> problems_;
        std::vector<int> tabs_;
    };

    class run_editor_model final : public QAbstractListModel
    {
        Q_OBJECT
        Q_PROPERTY(QStringList tabs READ tabs NOTIFY files_changed)
        Q_PROPERTY(int currentTab READ current_tab WRITE set_current_tab NOTIFY current_tab_changed)
        // "scenario", "world_setup", "host_setup": which add and remove buttons the tab has
        Q_PROPERTY(QString currentKind READ current_kind NOTIFY current_tab_changed)
        Q_PROPERTY(QString scenarioPath READ scenario_path NOTIFY files_changed)
        Q_PROPERTY(bool dirty READ dirty NOTIFY files_changed)
        Q_PROPERTY(bool editingAllowed READ editing_allowed NOTIFY editing_allowed_changed)
        // What the last refused edit or file command said; empty when nothing did
        Q_PROPERTY(QString message READ message NOTIFY message_changed)
        // The files that changed since they were pinned, a line each (04 §2.6)
        Q_PROPERTY(QStringList changedFiles READ changed_files NOTIFY files_changed)
        Q_PROPERTY(bool canUndo READ can_undo NOTIFY undo_changed)
        Q_PROPERTY(bool canRedo READ can_redo NOTIFY undo_changed)
        Q_PROPERTY(QString undoText READ undo_text NOTIFY undo_changed)
        Q_PROPERTY(QString redoText READ redo_text NOTIFY undo_changed)
        // -1: no pick armed; -2: a new spawn; otherwise the spawn's index
        Q_PROPERTY(int pickingSpawn READ picking_spawn NOTIFY picking_spawn_changed)
        // The row a problem jumped to; empty: none
        Q_PROPERTY(QString focusPath READ focus_path NOTIFY focus_changed)
        Q_PROPERTY(QObject* problems READ problems CONSTANT)

    public:
        enum roles
        {
            path_role = Qt::UserRole + 1,
            section_role,
            label_role,
            kind_role,
            value_role,
            options_role,
            hint_role,
            problem_role, // the row's first diagnostic, or empty
            editable_role,
            item_role, // a spawn's index for its pose row, a host's or a sensor's for the remove buttons; -1 otherwise
        };

        // One editable value of the current tab
        struct field
        {
            QString path;
            QString section;
            QString label;
            QString kind = QStringLiteral("text");
            QString value;
            QStringList options;
            QString hint;
            bool presentation = false; // editable in every state
            int item = -1;
            // Empty: valid. Absent: anything goes.
            std::function<QString(const QString&)> check;
            // The edit; null for a read-only row
            std::function<std::unique_ptr<QUndoCommand>(const QString&)> make;
        };

        // The context outlives the model
        explicit run_editor_model(io::io_context& io, QObject* parent = nullptr);
        ~run_editor_model() override;

        simulation::run_file_model& files() noexcept
        {
            return files_;
        }

        QUndoStack& undo_stack() noexcept
        {
            return undo_;
        }

        // Whether the simulation is stopped (03 §3): editing is allowed only then
        void set_stopped(bool stopped);

        // The bound World's and hosts' catalogues (from their describes), in scenario order
        void set_connections(const simulation::connection_state& state);
        // The same, as catalogue views (tests)
        void set_catalogues(
            std::optional<avis::simulation::world_catalogue> world,
            std::vector<avis::simulation::host_catalogue> hosts);

        // The last load's diagnostics, as the simulation thread reported them: process is the World's id or a host's
        void set_load_problems(const std::vector<avis::simulation::diagnostic>& problems);

        // Writes the autosaves now (the fatal error hook, 12.16)
        void autosave_now();

        // The camera controller's click while a spawn pick is armed: a ray in the run frame. False when no pick is
        // armed (the click picks an entity as usual).
        bool ground_clicked(const Eigen::Vector3f& origin, const Eigen::Vector3f& direction);

        // ---- properties

        QStringList tabs() const;
        int current_tab() const noexcept
        {
            return current_tab_;
        }
        void set_current_tab(int tab);
        QString current_kind() const;
        QString scenario_path() const;
        bool dirty() const
        {
            return files_.dirty();
        }
        bool editing_allowed() const noexcept
        {
            return stopped_;
        }
        const QString& message() const noexcept
        {
            return message_;
        }
        QStringList changed_files() const;
        bool can_undo() const
        {
            return undo_.canUndo();
        }
        bool can_redo() const
        {
            return undo_.canRedo();
        }
        QString undo_text() const
        {
            return undo_.undoText();
        }
        QString redo_text() const
        {
            return undo_.redoText();
        }
        int picking_spawn() const noexcept
        {
            return picking_spawn_;
        }
        const QString& focus_path() const noexcept
        {
            return focus_path_;
        }
        QObject* problems() noexcept
        {
            return &problems_;
        }
        problems_model& problem_list() noexcept
        {
            return problems_;
        }

        // The rows of the current tab, for tests
        const std::vector<field>& fields() const noexcept
        {
            return fields_;
        }

        // The tab a diagnostic's path belongs to
        int tab_of(const std::string& path) const;

        // ---- QML

        Q_INVOKABLE void newRun();
        Q_INVOKABLE bool open(const QUrl& file);
        Q_INVOKABLE bool openPath(const QString& path);
        Q_INVOKABLE bool save();
        Q_INVOKABLE bool saveAs(const QUrl& file);
        Q_INVOKABLE bool exportRun(const QUrl& folder);
        Q_INVOKABLE bool revertRun();
        Q_INVOKABLE void acceptChanges();
        Q_INVOKABLE void undo();
        Q_INVOKABLE void redo();

        // As you type: why the text isn't valid for the row, or empty
        Q_INVOKABLE QString check(int row, const QString& text) const;
        // The row's edit, through the undo stack. False when it was refused (check, or `message` says why).
        Q_INVOKABLE bool setValue(int row, const QString& text);
        // The row whose path is the problem's, or the nearest one; -1 when none is close
        Q_INVOKABLE int indexOfPath(const QString& path) const;
        // A problem's row: its tab becomes current and focusPath its path
        Q_INVOKABLE void jumpTo(const QString& path);

        Q_INVOKABLE void addHost();
        Q_INVOKABLE void removeHost(int index);
        Q_INVOKABLE void addSpawn();
        Q_INVOKABLE void removeSpawn(int index);
        Q_INVOKABLE void addSensor();
        Q_INVOKABLE void removeSensor(int index);
        // -1 cancels
        Q_INVOKABLE void pickSpawn(int index);

        int rowCount(const QModelIndex& parent = {}) const override;
        QVariant data(const QModelIndex& index, int role) const override;
        QHash<int, QByteArray> roleNames() const override;

    Q_SIGNALS:
        void files_changed();
        void current_tab_changed();
        void editing_allowed_changed();
        void message_changed();
        void undo_changed();
        void picking_spawn_changed();
        void focus_changed();
        // The run changed (an edit, an open, a save): what Start uses
        void run_changed();
        // The scenario's host ids, after an open or an edit that changed them (12 §6.2)
        void scenario_hosts_changed(const QStringList& host_ids);
        // A scenario was opened or saved at path (File → Recent)
        void file_used(const QString& path);

    private:
        // Rebuilds the rows and the problems, after any change
        void refresh();
        void after_replace(); // a new, opened or reverted run
        void set_message(const QString& text);
        commands::command_hooks hooks();
        void push(std::unique_ptr<QUndoCommand> command);
        bool refuse_if_running();

        std::vector<field> build_scenario();
        std::vector<field> build_world();
        std::vector<field> build_host_setup(std::size_t host);

        simulation::run_file_model files_;
        QUndoStack undo_;
        problems_model problems_;
        QTimer autosave_timer_;
        std::vector<field> fields_;
        QStringList host_ids_;
        int current_tab_ = 0;
        bool stopped_ = true;
        int picking_spawn_ = -1;
        QString message_;
        QString focus_path_;
    };
} // namespace avis::workbench::ui

#endif
