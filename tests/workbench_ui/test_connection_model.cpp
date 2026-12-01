// 12.18: ui::connection_model, the Connect dialog's data

#include "ui/connection_model.h"
#include "ui_tests.h"

#include <QSignalSpy>
#include <QTest>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace
{
    namespace protocol = avis::network::protocol;
    namespace simulation = avis::workbench::simulation;

    using avis::workbench::ui::connection_model;

    // Endpoints are only asked for their ids
    class named_world final : public simulation::world_endpoint
    {
    public:
        explicit named_world(std::string id) : id_{ std::move(id) } {}

        const std::string& id() const noexcept override
        {
            return id_;
        }

        avis::any_sender_of<protocol::world::describe_reply> describe() override
        {
            return stdexec::just_stopped();
        }

        avis::any_sender_of<protocol::world::connect_reply> connect() override
        {
            return stdexec::just_stopped();
        }

        avis::any_sender_of<protocol::world::disconnect_reply> disconnect(std::chrono::milliseconds) override
        {
            return stdexec::just_stopped();
        }

        avis::any_sender_of<protocol::world::load_reply> load(const protocol::world::load_request&) override
        {
            return stdexec::just_stopped();
        }

        avis::any_sender_of<protocol::world::step_result> step(const protocol::world::step_request&) override
        {
            return stdexec::just_stopped();
        }

        avis::any_sender_of<protocol::world::unload_reply> unload() override
        {
            return stdexec::just_stopped();
        }

        avis::any_sender_of<protocol::world::asset_reply> asset(std::uint64_t, std::uint8_t, std::uint64_t) override
        {
            return stdexec::just_stopped();
        }

    private:
        std::string id_;
    };

    class named_host final : public simulation::host_endpoint
    {
    public:
        named_host(std::string id, std::string as_host_id) : id_{ std::move(id) }, as_host_id_{ std::move(as_host_id) }
        {}

        const std::string& id() const noexcept override
        {
            return id_;
        }

        const std::string& as_host_id() const noexcept override
        {
            return as_host_id_;
        }

        avis::any_sender_of<protocol::host::describe_reply> describe() override
        {
            return stdexec::just_stopped();
        }

        avis::any_sender_of<protocol::host::connect_reply> connect() override
        {
            return stdexec::just_stopped();
        }

        avis::any_sender_of<protocol::host::disconnect_reply> disconnect(std::chrono::milliseconds) override
        {
            return stdexec::just_stopped();
        }

        avis::any_sender_of<protocol::host::load_reply> load(const protocol::host::load_request&) override
        {
            return stdexec::just_stopped();
        }

        avis::any_sender_of<protocol::host::unload_reply> unload() override
        {
            return stdexec::just_stopped();
        }

        avis::any_sender_of<protocol::host::layers_reply> layers(const protocol::host::layers_request&) override
        {
            return stdexec::just_stopped();
        }

    private:
        std::string id_;
        std::string as_host_id_;
    };

    simulation::discovered_world found_world(const std::string& id, const std::string& zenoh_id)
    {
        simulation::discovered_world peer{ .zenoh_id = zenoh_id };
        peer.description.world_id = id;
        peer.description.host_name = "machine";
        peer.description.world_version = "1.0";
        peer.description.worlds = { { .world_id = "town", .name = "Town" }, { .world_id = "unnamed" } };
        peer.description.gpu.features = protocol::world::required_gpu_features;
        return peer;
    }

    simulation::discovered_host found_host(const std::string& id, const std::string& zenoh_id)
    {
        simulation::discovered_host peer{ .zenoh_id = zenoh_id };
        peer.description.host_id = id;
        peer.description.models = { { .name = "lane_follower" } };
        return peer;
    }

    simulation::connection_state connected_state()
    {
        simulation::connection_state state;
        state.searched = true;
        state.peers.worlds = { found_world("world-0", "z1"), found_world("world-1", "z2") };
        state.peers.worlds[1].description.binding = { .state = protocol::binding_state::bound, .session_id = "other" };
        state.peers.hosts = { found_host("dh-0", "z3"), found_host("dh-1", "z4") };
        state.peers.hosts[1].conflict = true;
        state.scenario_hosts = { "host-a", "host-b" };
        state.world = simulation::bound_world{ .zenoh_id = "z1",
                                               .description = state.peers.worlds[0].description,
                                               .endpoint = std::make_shared<named_world>("world-0") };
        state.hosts = { { .slot = "host-a",
                          .zenoh_id = "z3",
                          .description = state.peers.hosts[0].description,
                          .endpoint = std::make_shared<named_host>("dh-0", "host-a") } };
        return state;
    }

    class connection_model_test final : public QObject
    {
        Q_OBJECT

    private Q_SLOTS:
        void starts_without_connections()
        {
            connection_model model{ {} };
            QVERIFY(!model.busy());
            QVERIFY(!model.searched());
            QVERIFY(model.worlds().isEmpty());
            QCOMPARE(model.summary(), QString{ "not connected" });
        }

        void lists_what_was_found_and_bound()
        {
            connection_model model{ {} };
            QSignalSpy changed{ &model, &connection_model::state_changed };
            model.set_state(connected_state());
            QCOMPARE(changed.count(), 1);

            const QVariantList worlds = model.worlds();
            QCOMPARE(worlds.size(), 2);
            const QVariantMap first = worlds[0].toMap();
            QCOMPARE(first["id"].toString(), QString{ "world-0" });
            QCOMPARE(first["machine"].toString(), QString{ "machine" });
            QCOMPARE(first["catalogue"].toString(), QString{ "Town, unnamed" });
            QCOMPARE(first["status"].toString(), QString{ "connected" });
            QVERIFY(first["selectable"].toBool());
            const QVariantMap second = worlds[1].toMap();
            QCOMPARE(second["status"].toString(), QString{ "busy" });
            QVERIFY(!second["selectable"].toBool());
            QVERIFY(second["details"].toString().contains("other"));

            const QVariantList hosts = model.hosts();
            QCOMPARE(hosts[0].toMap()["slot"].toString(), QString{ "host-a" });
            QCOMPARE(hosts[0].toMap()["catalogue"].toString(), QString{ "lane_follower" });
            QCOMPARE(hosts[1].toMap()["status"].toString(), QString{ "duplicate id" });
            QVERIFY(!hosts[1].toMap()["selectable"].toBool());

            const QVariantList places = model.scenario_hosts();
            QCOMPARE(places.size(), 2);
            QCOMPARE(places[0].toMap()["host"].toString(), QString{ "dh-0" });
            QCOMPARE(places[1].toMap()["host"].toString(), QString{});
            QCOMPARE(model.world(), QString{ "world-0" });
            QCOMPARE(model.summary(), QString{ "World world-0, 1 of 2 hosts" });
        }

        void shows_a_world_without_the_gpu_features_and_the_problems()
        {
            simulation::connection_state state;
            state.peers.worlds = { found_world("world-0", "z1") };
            state.peers.worlds[0].description.gpu = { .adapter_name = "old GPU" };
            state.peers.worlds[0].compatible = false;
            state.peers.problems = { "a node without a link" };
            state.messages = { "the host is busy" };
            connection_model model{ {} };
            model.set_state(std::move(state));
            const QVariantMap world = model.worlds()[0].toMap();
            QVERIFY(world["details"].toString().contains("old GPU"));
            QCOMPARE(world["status"].toString(), QString{ "other protocol" });
            QCOMPARE(model.messages(), (QStringList{ "the host is busy", "a node without a link" }));
        }

        void forwards_the_dialogs_commands()
        {
            int refreshes = 0;
            std::string world;
            std::map<std::string, std::string> hosts;
            connection_model model{ { .refresh = [&] { ++refreshes; },
                                      .connect =
                                          [&](std::string world_id, std::map<std::string, std::string> by_slot)
                                      {
                                          world = std::move(world_id);
                                          hosts = std::move(by_slot);
                                      } } };
            model.refresh();
            QCOMPARE(refreshes, 1);
            model.connectTo("world-0", { { "host-a", "dh-0" }, { "host-b", "" } });
            QCOMPARE(world, std::string{ "world-0" });
            QCOMPARE(hosts.size(), std::size_t{ 2 });
            QCOMPARE(hosts["host-a"], std::string{ "dh-0" });
            QCOMPARE(hosts["host-b"], std::string{});
        }

        void says_when_the_last_used_ones_changed()
        {
            connection_model model{ {} };
            QSignalSpy changed{ &model, &connection_model::last_used_changed };
            model.set_state({});
            QCOMPARE(changed.count(), 0);
            simulation::connection_state state;
            state.last_used.world = "world-0";
            model.set_state(state);
            model.set_state(state);
            QCOMPARE(changed.count(), 1);
            QCOMPARE(model.state().last_used.world, std::string{ "world-0" });
        }
    };
} // namespace

namespace avis::workbench_ui_tests
{
    std::unique_ptr<QObject> make_connection_model_test()
    {
        return std::make_unique<connection_model_test>();
    }
} // namespace avis::workbench_ui_tests

#include "test_connection_model.moc"
