// 12.24: the tile cache and the tile fetcher. A missing tile is fetched from the World once, then read from the cache,
// also by the world tile representation of a later session; the cache evicts the least recently used file over its
// limit, in an order that survives reopening it.

#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"
#include "representation/material_cache.h"
#include "representation/presentation_state.h"
#include "representation/shared_assets.h"
#include "representation/world_tile_representation.h"
#include "world_tiles/tile_cache.h"
#include "world_tiles/tile_fetcher.h"

#include "avis/runtime.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/rendering.h"
#include "avis/scene/scene.h"
#include "avis/threading/parallel_helpers.h"
#include "avis/world_asset/world_asset_pack.h"

#include <stdexec/execution.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <xxhash.h>

#include "../world_asset/world_asset_test_support.h"

using namespace std::chrono_literals;

namespace
{
    namespace representation = avis::workbench::representation;
    namespace world_tiles = avis::workbench::world_tiles;
    namespace scene = avis::scene;
    using avis::network::protocol::world::asset_reply;

    std::vector<std::byte> read_bytes(const std::filesystem::path& path)
    {
        std::ifstream file{ path, std::ios::binary };
        const std::vector<char> text{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
        std::vector<std::byte> bytes(text.size());
        std::memcpy(bytes.data(), text.data(), text.size());
        return bytes;
    }

    std::uint64_t hash_of(const std::vector<std::byte>& bytes)
    {
        return XXH3_64bits(bytes.data(), bytes.size());
    }

    std::vector<std::byte> bytes_of(const std::string& text)
    {
        std::vector<std::byte> bytes(text.size());
        std::memcpy(bytes.data(), text.data(), text.size());
        return bytes;
    }

    // A World that serves files by hash and counts what it's asked for
    struct fake_world
    {
        std::vector<std::vector<std::byte>> files;
        std::vector<std::uint64_t> asked;

        world_tiles::tile_fetch fetch()
        {
            return [this](const std::uint64_t, const std::uint8_t, const std::uint64_t hash)
                       -> avis::any_sender_of<asset_reply>
            {
                asked.push_back(hash);
                for (const std::vector<std::byte>& file : files)
                {
                    if (hash_of(file) == hash)
                    {
                        return stdexec::just(asset_reply{ .contents = file });
                    }
                }
                return stdexec::just_error(
                    avis::make_error(avis::generic_error_kind::invalid_configuration, "no such tile"));
            };
        }
    };

    std::filesystem::path store(world_tiles::tile_cache& cache, const std::vector<std::byte>& contents)
    {
        avis::result<std::filesystem::path> stored =
            avis::threading::sync_wait_result(cache.store(hash_of(contents), contents));
        REQUIRE(stored.has_value());
        return *stored;
    }

    // The world tile representation and what it needs, on one cache
    class session
    {
    public:
        session(world_tiles::tile_cache& cache, world_tiles::tile_fetch fetch)
        {
            auto created = representation::shared_assets::create(assets_);
            REQUIRE(created.has_value());
            shared_ = std::move(*created);
            materials_ = std::make_unique<representation::material_cache>(assets_);
            scene_ = std::make_unique<scene::scene>(assets_);
            tiles_ =
                std::make_unique<representation::world_tile_representation>(assets_, *materials_, *shared_, &cache);
            tiles_->set_fetch(std::move(fetch));
        }

        ~session()
        {
            tiles_.reset();
            scene_.reset();
            materials_.reset();
            shared_.reset();
        }

        scene::entity add_tile(const avis::world_asset::tile_entry& entry)
        {
            const avis::result<scene::entity> tile =
                scene_->create_entity({ .name = "tile", .category = scene::entity_category::world_tile });
            REQUIRE(tile.has_value());
            scene_->registry().emplace<scene::components::world_tile>(
                *tile,
                scene::components::world_tile{ .tile_id = entry.tile.value(),
                                               .anchor_cell = entry.anchor.value(),
                                               .lods = { { .lod = entry.lod, .hash = entry.gltf_hash } },
                                               .bounds = { .minimum = entry.aabb_min, .maximum = entry.aabb_max } });
            return *tile;
        }

        // Updates until the tile draws its mesh, or 10 s go by
        bool wait_for_mesh(const scene::entity tile)
        {
            for (int attempt = 0; attempt < 1000; ++attempt)
            {
                scene_->update_world_transforms();
                tiles_->update(*scene_, state_);
                if (tiles_->mesh_part(tile) != entt::null)
                {
                    return true;
                }
                std::this_thread::sleep_for(10ms);
            }
            return false;
        }

        representation::world_tile_representation& tiles()
        {
            return *tiles_;
        }

        scene::scene& world()
        {
            return *scene_;
        }

    private:
        scene::asset_cache assets_{ avis::runtime::io_context() };
        std::unique_ptr<representation::shared_assets> shared_;
        std::unique_ptr<representation::material_cache> materials_;
        std::unique_ptr<scene::scene> scene_;
        std::unique_ptr<representation::world_tile_representation> tiles_;
        representation::presentation_state state_ = representation::presentation_state::from_settings({});
    };
} // namespace

TEST_CASE_METHOD(
    avis::tests::runtime_fixture,
    "tile cache: a missing tile is fetched once and then read from the cache",
    "[workbench]")
{
    avis::tests::temporary_directory folder;
    auto pack = avis::world_asset::world_asset_pack::open(avis::tests::world_asset::fixture_directory());
    REQUIRE(pack.has_value());
    const std::optional<avis::world_asset::tile_entry> entry =
        pack->index().find(avis::tests::world_asset::fixture_tile_a(), 20);
    REQUIRE(entry.has_value());
    fake_world world{ .files = { read_bytes(pack->tile_path(*entry)) } };
    REQUIRE(hash_of(world.files[0]) == entry->gltf_hash);

    auto opened = world_tiles::tile_cache::open(avis::runtime::io_context(), { .path = folder.path() / "tiles" });
    REQUIRE(opened.has_value());
    world_tiles::tile_cache& cache = **opened;
    CHECK(cache.count() == 0);

    SECTION("the representation fetches it, loads it and draws it")
    {
        {
            session first{ cache, world.fetch() };
            const scene::entity tile = first.add_tile(*entry);
            first.world().update_world_transforms();
            first.tiles().update(first.world(), representation::presentation_state::from_settings({}));
            CHECK(first.tiles().bounds_part(tile) != entt::null); // its bounds until it's in
            REQUIRE(first.wait_for_mesh(tile));
            CHECK(first.tiles().bounds_part(tile) == entt::null);
            CHECK(
                first.world().registry().get<scene::components::represents>(first.tiles().mesh_part(tile)).owner ==
                tile);
            CHECK(first.tiles().statistics().drawn == 1);
            CHECK(first.tiles().statistics().bytes > 0);
        }
        CHECK(world.asked == std::vector<std::uint64_t>{ entry->gltf_hash });
        CHECK(cache.contains(entry->gltf_hash));
        CHECK(std::filesystem::exists(cache.path_of(entry->gltf_hash)));

        // A later session reads it from the cache, without asking
        session second{ cache, world.fetch() };
        const scene::entity tile = second.add_tile(*entry);
        REQUIRE(second.wait_for_mesh(tile));
        CHECK(world.asked.size() == 1);
    }

    SECTION("the fetcher asks once, at most 4 at a time, and not again for one that failed")
    {
        world_tiles::tile_fetcher fetcher{ cache };
        fetcher.want({ { .tile_id = 1, .lod = 20, .hash = entry->gltf_hash } }); // no fetch function yet
        CHECK(fetcher.started() == 0);

        fetcher.set_fetch(world.fetch());
        std::vector<world_tiles::tile_request> wanted{ { .tile_id = 1, .lod = 20, .hash = entry->gltf_hash } };
        for (std::uint64_t missing = 1; missing <= 5; ++missing)
        {
            wanted.push_back({ .tile_id = 1 + missing, .lod = 20, .hash = missing }); // the World doesn't have these
        }
        fetcher.want(wanted);
        CHECK(fetcher.in_flight() == world_tiles::tile_fetcher::maximum_in_flight);
        CHECK(world.asked.front() == entry->gltf_hash); // most wanted first

        std::vector<std::uint64_t> stored;
        for (int attempt = 0; attempt < 500 && (fetcher.in_flight() != 0 || fetcher.queued() != 0); ++attempt)
        {
            const std::vector<std::uint64_t> now = fetcher.poll();
            stored.insert(stored.end(), now.begin(), now.end());
            std::this_thread::sleep_for(5ms);
        }
        CHECK(stored == std::vector<std::uint64_t>{ entry->gltf_hash });
        CHECK(world.asked.size() == 6);
        CHECK(cache.contains(entry->gltf_hash));

        // Wanted again: the cached one and the failed ones aren't asked for
        fetcher.want(wanted);
        CHECK(fetcher.in_flight() == 0);
        CHECK(world.asked.size() == 6);
        // A new run asks for the failed ones again
        fetcher.set_fetch(world.fetch());
        fetcher.want(wanted);
        CHECK(world.asked.size() == 10);
    }

    SECTION("a file that isn't the hash is refused")
    {
        const std::vector<std::byte> wrong = bytes_of("not a tile");
        const avis::result<std::filesystem::path> stored =
            avis::threading::sync_wait_result(cache.store(entry->gltf_hash, wrong));
        CHECK_FALSE(stored.has_value());
        CHECK_FALSE(cache.contains(entry->gltf_hash));
    }
}

TEST_CASE_METHOD(
    avis::tests::runtime_fixture, "tile cache: the least recently used file goes over the limit", "[workbench]")
{
    avis::tests::temporary_directory folder;
    const std::filesystem::path path = folder.path() / "tiles";
    const std::vector<std::byte> a = bytes_of(std::string(100, 'a'));
    const std::vector<std::byte> b = bytes_of(std::string(100, 'b'));
    const std::vector<std::byte> c = bytes_of(std::string(100, 'c'));
    const std::vector<std::byte> d = bytes_of(std::string(100, 'd'));

    {
        auto opened = world_tiles::tile_cache::open(avis::runtime::io_context(), { .path = path, .size_limit = 300 });
        REQUIRE(opened.has_value());
        world_tiles::tile_cache& cache = **opened;
        store(cache, a);
        std::this_thread::sleep_for(20ms); // distinct last-write times
        store(cache, b);
        std::this_thread::sleep_for(20ms);
        store(cache, c);
        CHECK(cache.count() == 3);
        CHECK(cache.size_bytes() == 300);

        // a is used again, so b is now the least recently used
        std::this_thread::sleep_for(20ms);
        REQUIRE(cache.find(hash_of(a)).has_value());
        std::this_thread::sleep_for(20ms);
        store(cache, d);
        CHECK(cache.count() == 3);
        CHECK(cache.size_bytes() == 300);
        CHECK_FALSE(cache.contains(hash_of(b)));
        CHECK_FALSE(std::filesystem::exists(cache.path_of(hash_of(b))));
        CHECK(cache.contains(hash_of(a)));
        CHECK(cache.contains(hash_of(c)));
        CHECK(cache.contains(hash_of(d)));
        CHECK_FALSE(cache.find(hash_of(b)).has_value());
    }

    // Reopened with a smaller limit: the order is the files' last-write times, so c goes first, then a; and a write
    // that didn't finish is removed
    {
        std::ofstream{ path / "0123456789abcdef.glb.1234-1.tmp" } << "half";
        std::ofstream{ path / "notes.txt" } << "not a tile";
        auto opened = world_tiles::tile_cache::open(avis::runtime::io_context(), { .path = path, .size_limit = 150 });
        REQUIRE(opened.has_value());
        world_tiles::tile_cache& cache = **opened;
        CHECK(cache.count() == 1);
        CHECK(cache.contains(hash_of(d)));
        CHECK_FALSE(std::filesystem::exists(path / "0123456789abcdef.glb.1234-1.tmp"));
        CHECK(std::filesystem::exists(path / "notes.txt")); // not the cache's
    }

    CHECK(world_tiles::tile_hash_of("00000000000000ff.glb") == std::uint64_t{ 0xff });
    CHECK_FALSE(world_tiles::tile_hash_of("00000000000000FF.glb"));
    CHECK_FALSE(world_tiles::tile_hash_of("ff.glb"));
    CHECK_FALSE(world_tiles::tile_hash_of("00000000000000ff.gltf"));
}
