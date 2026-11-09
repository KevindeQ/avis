// 12.13: ui::selection_model, the one selected entity the scene tree, the inspector and picking share

#include "ui/selection_model.h"
#include "ui_tests.h"

#include <QSignalSpy>
#include <QTest>

#include <memory>
#include <variant>
#include <vector>

namespace
{
    namespace scene = avis::scene;
    namespace simulation = avis::visualizer::simulation;
    using avis::visualizer::ui::selection_model;

    scene::tree_change
        added(const scene::object_id id, const scene::object_id parent = 0, const scene::object_id owner = 0)
    {
        return { .kind = scene::tree_change_kind::added,
                 .id = id,
                 .parent = parent,
                 .name = "entity",
                 .category = owner != 0 ? scene::entity_category::helper : scene::entity_category::vehicle,
                 .hidden = owner != 0,
                 .owner = owner };
    }

    scene::tree_change removed(const scene::object_id id)
    {
        return { .kind = scene::tree_change_kind::removed, .id = id };
    }

    scene::tree_change moved(const scene::object_id id, const scene::object_id parent)
    {
        return { .kind = scene::tree_change_kind::moved, .id = id, .parent = parent };
    }

    // What the model sent: the selected id for select_entity, 0 for clear_selection
    struct recorder
    {
        std::vector<scene::object_id> sent;

        std::function<void(simulation::simulation_command)> post()
        {
            return [this](simulation::simulation_command command)
            {
                if (const auto* select = std::get_if<simulation::select_entity>(&command))
                {
                    sent.push_back(select->id);
                }
                else if (std::holds_alternative<simulation::clear_selection>(command))
                {
                    sent.push_back(0);
                }
                else
                {
                    QFAIL("the selection model sent something other than select or clear");
                }
            };
        }
    };

    class selection_model_test final : public QObject
    {
        Q_OBJECT

    private Q_SLOTS:
        void sends_each_change_once()
        {
            recorder record;
            selection_model model{ record.post() };
            QSignalSpy changed{ &model, &selection_model::selection_changed };
            model.apply_tree_changes({ added(1), added(2) });

            model.select(1);
            model.select(1); // the same: nothing sent
            QCOMPARE(model.selected_id(), scene::object_id{ 1 });
            QVERIFY(model.has_selection());
            model.select(2);
            model.clear();
            model.clear(); // already clear
            model.select(0); // the same as clear

            QCOMPARE(record.sent, (std::vector<scene::object_id>{ 1, 2, 0 }));
            QCOMPARE(changed.count(), 3);
            QVERIFY(!model.has_selection());
        }

        void a_helper_selects_its_owner()
        {
            recorder record;
            selection_model model{ record.post() };
            // A vehicle, its label helper (hidden, represents the vehicle) and a sensor under it
            model.apply_tree_changes({ added(1), added(0x8000'0001, 1, 1), added(3, 1) });

            model.select(0x8000'0001); // a pick on the label
            QCOMPARE(model.selected_id(), scene::object_id{ 1 });
            model.select(1); // the vehicle itself: already selected
            model.select(0x8000'0001); // the label again: still the vehicle
            QCOMPARE(record.sent, (std::vector<scene::object_id>{ 1 }));

            // Unhidden (it lost `represents`): it's selectable itself
            model.apply_tree_changes(
                { { .kind = scene::tree_change_kind::renamed, .id = 0x8000'0001, .parent = 1, .hidden = false } });
            model.select(0x8000'0001);
            QCOMPARE(model.selected_id(), scene::object_id{ 0x8000'0001 });
        }

        void an_unknown_id_clears()
        {
            recorder record;
            selection_model model{ record.post() };
            model.apply_tree_changes({ added(1) });
            model.select(1);
            model.select(42); // not in the tree (removed meanwhile, say)
            QVERIFY(!model.has_selection());
            QCOMPARE(record.sent, (std::vector<scene::object_id>{ 1, 0 }));
        }

        void clears_when_its_entity_is_removed()
        {
            recorder record;
            selection_model model{ record.post() };
            QSignalSpy changed{ &model, &selection_model::selection_changed };
            model.apply_tree_changes({ added(1), added(2, 1), added(3, 2), added(4) });

            // Another subtree going doesn't matter
            model.select(3);
            model.apply_tree_changes({ removed(4) });
            QCOMPARE(model.selected_id(), scene::object_id{ 3 });
            QVERIFY(!model.contains(4));

            // Its grandparent's subtree goes, with one removed change for the root: the selection clears, and nothing
            // is sent (the simulation thread cleared its own)
            model.apply_tree_changes({ removed(1) });
            QVERIFY(!model.has_selection());
            QCOMPARE(changed.count(), 2);
            QCOMPARE(record.sent, (std::vector<scene::object_id>{ 3 }));
            QVERIFY(!model.contains(1));
            QVERIFY(!model.contains(2));
            QVERIFY(!model.contains(3));
        }

        void follows_moves()
        {
            recorder record;
            selection_model model{ record.post() };
            model.apply_tree_changes({ added(1), added(2), added(3, 1) });
            model.select(3);

            // Moved from under 1 to under 2: removing 1 keeps it, removing 2 takes it
            model.apply_tree_changes({ moved(3, 2), removed(1) });
            QCOMPARE(model.selected_id(), scene::object_id{ 3 });
            model.apply_tree_changes({ removed(2) });
            QVERIFY(!model.has_selection());

            // Removing the selected entity itself, in the same batch that added it
            model.apply_tree_changes({ added(5) });
            model.select(5);
            model.apply_tree_changes({ added(6, 5), removed(5) });
            QVERIFY(!model.has_selection());
            QVERIFY(!model.contains(6));
        }
    };
} // namespace

std::unique_ptr<QObject> avis::visualizer_ui_tests::make_selection_model_test()
{
    return std::make_unique<selection_model_test>();
}

#include "test_selection_model.moc"
