// 12.14: ui::scene_tree_model and its search filter, the scene tree panel's entities

#include "ui/scene_tree_model.h"
#include "ui_tests.h"

#include <QAbstractItemModelTester>
#include <QSignalSpy>
#include <QTest>

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace
{
    namespace scene = avis::scene;
    namespace simulation = avis::visualizer::simulation;
    using avis::visualizer::ui::scene_tree_filter_model;
    using avis::visualizer::ui::scene_tree_model;

    scene::tree_change added(
        const scene::object_id id,
        const scene::object_id parent = 0,
        const std::string& name = "entity",
        const bool hidden = false)
    {
        return { .kind = scene::tree_change_kind::added,
                 .id = id,
                 .parent = parent,
                 .name = name,
                 .category = hidden ? scene::entity_category::helper : scene::entity_category::object,
                 .hidden = hidden,
                 .owner = hidden ? parent : 0 };
    }

    // What the simulation thread's scene would have sent: the entities, their parents, names and `hidden`
    struct reference_tree
    {
        struct entry
        {
            scene::object_id parent = 0;
            std::string name;
            bool hidden = false;
        };

        std::map<scene::object_id, entry> entries;

        bool under(scene::object_id id, const scene::object_id ancestor) const
        {
            for (; id != 0; id = entries.at(id).parent)
            {
                if (id == ancestor)
                {
                    return true;
                }
            }
            return false;
        }

        // Not hidden, nor any ancestor
        bool shown(scene::object_id id) const
        {
            for (; id != 0; id = entries.at(id).parent)
            {
                if (entries.at(id).hidden)
                {
                    return false;
                }
            }
            return true;
        }

        void apply(const scene::tree_change& change)
        {
            switch (change.kind)
            {
            case scene::tree_change_kind::added:
                entries[change.id] = { .parent = change.parent, .name = change.name, .hidden = change.hidden };
                break;
            case scene::tree_change_kind::removed:
                {
                    std::vector<scene::object_id> doomed;
                    for (const auto& [id, value] : entries)
                    {
                        if (under(id, change.id))
                        {
                            doomed.push_back(id);
                        }
                    }
                    for (const scene::object_id id : doomed)
                    {
                        entries.erase(id);
                    }
                    break;
                }
            case scene::tree_change_kind::moved:
            case scene::tree_change_kind::renamed:
                entries[change.id] = { .parent = change.parent, .name = change.name, .hidden = change.hidden };
                break;
            }
        }

        // The shown children of `parent` (0: the roots), by id
        std::map<scene::object_id, std::string> children(const scene::object_id parent) const
        {
            std::map<scene::object_id, std::string> result;
            for (const auto& [id, value] : entries)
            {
                if (value.parent == parent && !value.hidden)
                {
                    result.emplace(id, value.name);
                }
            }
            return result;
        }
    };

    // Random changes the scene could send: adds (some hidden), subtree removals, moves to anything outside the
    // entity's own subtree, renames and hiding or unhiding
    class change_generator
    {
    public:
        explicit change_generator(const std::uint32_t seed) : random_{ seed } {}

        scene::tree_change next(const reference_tree& tree)
        {
            const int kind = pick(100);
            if (tree.entries.empty() || kind < 40)
            {
                const scene::object_id parent = pick(4) == 0 || tree.entries.empty() ? 0 : any(tree);
                return added(++last_id_, parent, "entity " + std::to_string(last_id_), pick(10) == 0);
            }
            const scene::object_id id = any(tree);
            const reference_tree::entry& entry = tree.entries.at(id);
            scene::tree_change change{ .id = id, .parent = entry.parent, .name = entry.name, .hidden = entry.hidden };
            if (kind < 55)
            {
                change.kind = scene::tree_change_kind::removed;
            }
            else if (kind < 75)
            {
                change.kind = scene::tree_change_kind::moved;
                const scene::object_id parent = pick(3) == 0 ? 0 : any(tree);
                change.parent = parent != 0 && tree.under(parent, id) ? 0 : parent;
            }
            else
            {
                change.kind = scene::tree_change_kind::renamed;
                if (pick(2) == 0)
                {
                    change.hidden = !change.hidden;
                }
                else
                {
                    change.name = "renamed " + std::to_string(pick(100'000));
                }
            }
            return change;
        }

    private:
        int pick(const int count)
        {
            return std::uniform_int_distribution<int>{ 0, count - 1 }(random_);
        }

        scene::object_id any(const reference_tree& tree)
        {
            auto entry = tree.entries.begin();
            std::advance(entry, pick(static_cast<int>(tree.entries.size())));
            return entry->first;
        }

        std::mt19937 random_;
        scene::object_id last_id_ = 0;
    };

    // Fetches every row under `parent`, then compares it with the reference, recursively
    void compare(
        scene_tree_model& model, const reference_tree& tree, const QModelIndex& parent, const scene::object_id id)
    {
        while (model.canFetchMore(parent))
        {
            model.fetchMore(parent);
        }
        std::map<scene::object_id, std::string> shown;
        std::vector<std::pair<QModelIndex, scene::object_id>> rows;
        for (int row = 0; row < model.rowCount(parent); ++row)
        {
            const QModelIndex index = model.index(row, 0, parent);
            const scene::object_id child = index.data(scene_tree_model::id_role).toString().toULongLong();
            QVERIFY2(tree.entries.contains(child), "a row for an entity the scene doesn't have");
            QVERIFY2(!tree.entries.at(child).hidden, "a hidden entity is shown");
            QCOMPARE(model.parent(index), parent);
            shown.emplace(child, index.data(scene_tree_model::name_role).toString().toStdString());
            rows.emplace_back(index, child);
        }
        QCOMPARE(shown, tree.children(id));
        for (const auto& [index, child] : rows)
        {
            compare(model, tree, index, child);
            if (QTest::currentTestFailed())
            {
                return;
            }
        }
    }

    // What the model sent the simulation thread
    struct recorder
    {
        std::vector<simulation::simulation_command> sent;

        std::function<void(simulation::simulation_command)> post()
        {
            return [this](simulation::simulation_command command) { sent.push_back(std::move(command)); };
        }
    };

    class scene_tree_model_test final : public QObject
    {
        Q_OBJECT

    private Q_SLOTS:
        void random_changes_match_a_reference_tree()
        {
            scene_tree_model model{ {} };
            QAbstractItemModelTester tester{ &model, QAbstractItemModelTester::FailureReportingMode::QtTest };
            scene_tree_filter_model filter;
            filter.set_tree(&model);
            QAbstractItemModelTester filter_tester{ &filter, QAbstractItemModelTester::FailureReportingMode::QtTest };

            reference_tree tree;
            change_generator generator{ 1214 };
            constexpr int total = 10'000;
            int applied = 0;
            std::mt19937 batches{ 7 };
            while (applied < total)
            {
                const int size = std::uniform_int_distribution<int>{ 1, 60 }(batches);
                std::vector<scene::tree_change> changes;
                for (int index = 0; index < size && applied < total; ++index, ++applied)
                {
                    changes.push_back(generator.next(tree));
                    tree.apply(changes.back());
                }
                model.apply_tree_changes(changes);
                QCOMPARE(model.entity_count(), static_cast<int>(tree.entries.size()));
                if (applied % 1000 < size)
                {
                    // Now and then the search runs, which fetches everything
                    filter.set_text(filter.text().isEmpty() ? QStringLiteral("7") : QString{});
                }
                if (QTest::currentTestFailed())
                {
                    return;
                }
            }

            compare(model, tree, {}, 0);
        }

        void hidden_entities_never_appear()
        {
            scene_tree_model model{ {} };
            QAbstractItemModelTester tester{ &model, QAbstractItemModelTester::FailureReportingMode::QtTest };

            // A vehicle with its label (hidden, represents it), something under the label, and a sensor
            model.apply_tree_changes(
                { added(1, 0, "car"),
                  added(2, 1, "label", true),
                  added(3, 2, "under the label"),
                  added(4, 1, "camera") });
            QCOMPARE(model.entity_count(), 4);
            QCOMPARE(model.rowCount(), 1);
            const QModelIndex car = model.index(0, 0);
            QCOMPARE(model.rowCount(car), 1);
            QCOMPARE(model.index(0, 0, car).data(scene_tree_model::name_role).toString(), QString{ "camera" });
            QVERIFY(!model.index_of(2).isValid());
            QVERIFY(!model.index_of(3).isValid());

            // It loses `represents`: it's shown, with what's under it
            model.apply_tree_changes(
                { { .kind = scene::tree_change_kind::renamed,
                    .id = 2,
                    .parent = 1,
                    .name = "label",
                    .hidden = false } });
            QCOMPARE(model.rowCount(car), 2);
            const QModelIndex label = model.index_of(2);
            QVERIFY(label.isValid());
            QCOMPARE(model.rowCount(label), 1);

            // And hidden again
            model.apply_tree_changes(
                { { .kind = scene::tree_change_kind::renamed,
                    .id = 2,
                    .parent = 1,
                    .name = "label",
                    .hidden = true } });
            QCOMPARE(model.rowCount(car), 1);
            QVERIFY(!model.index_of(3).isValid());

            // Moved out from under the hidden one: shown
            model.apply_tree_changes(
                { { .kind = scene::tree_change_kind::moved, .id = 3, .parent = 1, .name = "under the label" } });
            QCOMPARE(model.rowCount(car), 2);
            QVERIFY(model.index_of(3).isValid());

            // Removing the vehicle takes its subtree, hidden parts included
            model.apply_tree_changes({ { .kind = scene::tree_change_kind::removed, .id = 1 } });
            QCOMPARE(model.rowCount(), 0);
            QCOMPARE(model.entity_count(), 0);
        }

        void large_groups_fetch_in_pages()
        {
            // No QAbstractItemModelTester here: it fetches every page itself
            scene_tree_model model{ {} };

            std::vector<scene::tree_change> changes{ added(1, 0, "perception") };
            for (scene::object_id id = 100; id < 5100; ++id)
            {
                changes.push_back(added(id, 1, "object " + std::to_string(id)));
            }
            model.apply_tree_changes(changes);
            QCOMPARE(model.entity_count(), 5001);

            const QModelIndex group = model.index_of(1);
            QVERIFY(model.hasChildren(group));
            QCOMPARE(model.rowCount(group), scene_tree_model::page_size);
            QVERIFY(model.canFetchMore(group));
            QCOMPARE(model.index(499, 0, group).data(scene_tree_model::more_role).toBool(), true);
            QCOMPARE(model.index(498, 0, group).data(scene_tree_model::more_role).toBool(), false);

            QSignalSpy inserted{ &model, &QAbstractItemModel::rowsInserted };
            int pages = 0;
            while (model.canFetchMore(group))
            {
                model.fetchMore(group);
                ++pages;
                QCOMPARE(model.rowCount(group), std::min(5000, (pages + 1) * scene_tree_model::page_size));
            }
            QCOMPARE(pages, 9);
            QCOMPARE(inserted.count(), 9);
            QCOMPARE(model.index(4999, 0, group).data(scene_tree_model::more_role).toBool(), false);

            // A child that arrives after the first page waits for a fetch
            model.apply_tree_changes({ added(9000, 1, "late") });
            QCOMPARE(model.rowCount(group), 5000);
            QVERIFY(model.canFetchMore(group));
            QCOMPARE(model.index(4999, 0, group).data(scene_tree_model::more_role).toBool(), true);

            // Reaching an entity fetches the pages up to it; so does the search, all of them
            scene_tree_model fresh{ {} };
            fresh.apply_tree_changes(changes);
            const QModelIndex deep = fresh.index_of(4321);
            QVERIFY(deep.isValid());
            QCOMPARE(deep.row(), 4221);
            QCOMPARE(fresh.rowCount(fresh.index_of(1)), 4222);

            scene_tree_model searched{ {} };
            scene_tree_filter_model filter;
            filter.set_tree(&searched);
            searched.apply_tree_changes(changes);
            filter.set_text("object 50");
            // object 500 to 509, and 5000 to 5099
            QCOMPARE(filter.rowCount(filter.index(0, 0)), 110);
            QCOMPARE(searched.rowCount(searched.index_of(1)), 5000);
            QVERIFY(filter.indexOf("5099").isValid());
            QVERIFY(!filter.indexOf("4321").isValid()); // not a match
        }

        void toggles_stale_marker_and_commands()
        {
            recorder record;
            bool vehicle_trails = true;
            scene_tree_model model{ record.post(),
                                    [&](const scene::entity_category category)
                                    { return vehicle_trails && category == scene::entity_category::vehicle; } };
            QAbstractItemModelTester tester{ &model, QAbstractItemModelTester::FailureReportingMode::QtTest };
            model.apply_tree_changes(
                { { .kind = scene::tree_change_kind::added,
                    .id = 1,
                    .name = "car",
                    .category = scene::entity_category::vehicle },
                  added(2, 0, "cone") });
            QSignalSpy changed{ &model, &QAbstractItemModel::dataChanged };

            // Visibility: the entity's own toggle, sent once
            QVERIFY(model.entity_visible(2));
            model.set_entity_visible(2, false);
            model.set_entity_visible(2, false);
            QCOMPARE(model.index_of(2).data(scene_tree_model::entity_visible_role).toBool(), false);
            QCOMPARE(record.sent.size(), std::size_t{ 1 });
            const auto* visibility = std::get_if<simulation::set_entity_visibility>(&record.sent.back());
            QVERIFY(visibility != nullptr);
            QCOMPARE(visibility->id, scene::object_id{ 2 });
            QCOMPARE(visibility->visible, false);
            QCOMPARE(changed.count(), 1);

            // Trails: the category's until the entity has its own
            QVERIFY(model.trail_shown(1));
            QVERIFY(!model.trail_shown(2));
            model.set_trail_shown(1, false);
            QVERIFY(!model.trail_shown(1));
            vehicle_trails = false;
            model.set_trail_shown(1, true);
            QVERIFY(model.trail_shown(1));
            QCOMPARE(record.sent.size(), std::size_t{ 3 });
            QVERIFY(std::holds_alternative<simulation::set_entity_trail>(record.sent.back()));

            // The stale marker
            model.apply_stale_changes({ { .id = 1, .stale = true }, { .id = 42, .stale = true } });
            QCOMPARE(model.index_of(1).data(scene_tree_model::stale_role).toBool(), true);
            QCOMPARE(changed.count(), 2);
            model.apply_stale_changes({ { .id = 1, .stale = false } });
            QCOMPARE(model.index_of(1).data(scene_tree_model::stale_role).toBool(), false);
        }
    };
} // namespace

std::unique_ptr<QObject> avis::visualizer_ui_tests::make_scene_tree_model_test()
{
    return std::make_unique<scene_tree_model_test>();
}

#include "test_scene_tree_model.moc"
