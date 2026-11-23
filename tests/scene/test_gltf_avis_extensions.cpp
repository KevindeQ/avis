// The glTF importer's extension hook and AVIS_face_attributes (docs/tasks/16-geo-and-world-assets.md §16.4): a tile
// with the extension in extensionsUsed loads and its handler receives every array; bad arrays are
// face_attributes_invalid; the file loads without a handler; an unknown required extension still fails.

#include "helpers/runtime_fixture.h"
#include "helpers/temporary_directory.h"

#include "avis/runtime.h"
#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/assets/gltf.h"
#include "avis/scene/assets/gltf_extensions.h"
#include "avis/scene/error.h"
#include "avis/threading/parallel_helpers.h"
#include "avis/world_asset/class_table.h"
#include "avis/world_asset/error.h"
#include "avis/world_asset/face_attributes.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace avis;
using namespace avis::world_asset;

namespace
{
    // A two-triangle quad with per-face arrays, written as tile.gltf and tile.bin
    struct tile_description
    {
        std::vector<std::uint8_t> classes{ 1, 4 }; // road, kerb
        std::vector<std::uint8_t> materials{ 0, 0 };
        std::vector<std::uint8_t> reflectivity{ 26, 77 };
        std::vector<std::uint8_t> flags{ 0, face_filled | face_changed };
        std::string mode = "4"; // TRIANGLES
        std::string extension_object; // empty: the four accessors
        std::string extensions_used = R"(["AVIS_face_attributes"])";
        std::string extensions_required; // empty: none
        bool glb = false;
    };

    std::filesystem::path write_tile(const std::filesystem::path& directory, const tile_description& tile)
    {
        // Positions (4 × vec3), u16 indices (6), then the four u8 arrays
        std::vector<std::byte> bin;
        const auto append = [&](const void* data, const std::size_t size)
        {
            const auto* bytes = static_cast<const std::byte*>(data);
            bin.insert(bin.end(), bytes, bytes + size);
        };
        const std::array<float, 12> positions{ 0, 0, 0, 1, 0, 0, 1, 0, -1, 0, 0, -1 };
        const std::array<std::uint16_t, 6> indices{ 0, 1, 2, 0, 2, 3 };
        append(positions.data(), sizeof(positions));
        append(indices.data(), sizeof(indices));
        std::array<std::size_t, 4> offsets{};
        const std::array<const std::vector<std::uint8_t>*, 4> arrays{
            &tile.classes, &tile.materials, &tile.reflectivity, &tile.flags
        };
        for (std::size_t at = 0; at < arrays.size(); ++at)
        {
            offsets[at] = bin.size();
            append(arrays[at]->data(), arrays[at]->size());
        }
        while (bin.size() % 4 != 0)
        {
            bin.push_back(std::byte{ 0 });
        }

        std::string views =
            R"({"buffer":0,"byteOffset":0,"byteLength":48},{"buffer":0,"byteOffset":48,"byteLength":12})";
        std::string accessors =
            R"({"bufferView":0,"componentType":5126,"count":4,"type":"VEC3","min":[0,0,-1],"max":[1,0,0]},)"
            R"({"bufferView":1,"componentType":5123,"count":6,"type":"SCALAR"})";
        for (std::size_t at = 0; at < arrays.size(); ++at)
        {
            views += std::format(
                R"(,{{"buffer":0,"byteOffset":{},"byteLength":{}}})",
                offsets[at],
                std::max<std::size_t>(arrays[at]->size(), 1));
            accessors += std::format(
                R"(,{{"bufferView":{},"componentType":5121,"count":{},"type":"SCALAR"}})", 2 + at, arrays[at]->size());
        }
        const std::string extension = tile.extension_object.empty() ?
                                          R"({"class":2,"material":3,"reflectivity":4,"flags":5})" :
                                          tile.extension_object;
        const std::string required = tile.extensions_required.empty() ?
                                         "" :
                                         std::format(R"("extensionsRequired":{},)", tile.extensions_required);
        const std::string buffer_uri = tile.glb ? "" : R"("uri":"tile.bin",)";
        std::string json = std::format(
            R"({{"asset":{{"version":"2.0"}},"extensionsUsed":{},{})"
            R"("scene":0,"scenes":[{{"nodes":[0]}}],"nodes":[{{"mesh":0}}],)"
            R"("meshes":[{{"name":"tile","primitives":[{{"attributes":{{"POSITION":0}},"indices":1,"mode":{},)"
            R"("extensions":{{"AVIS_face_attributes":{},"AVIS_other":{{"ignored":true}}}}}}]}}],)"
            R"("buffers":[{{{}"byteLength":{}}}],"bufferViews":[{}],"accessors":[{}]}})",
            tile.extensions_used,
            required,
            tile.mode,
            extension,
            buffer_uri,
            bin.size(),
            views,
            accessors);

        if (!tile.glb)
        {
            std::ofstream{ directory / "tile.bin", std::ios::binary }.write(
                reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
            std::ofstream{ directory / "tile.gltf", std::ios::binary } << json;
            return directory / "tile.gltf";
        }

        while (json.size() % 4 != 0)
        {
            json += ' ';
        }
        std::vector<std::byte> glb;
        const auto u32 = [&](const std::uint32_t value)
        {
            const auto* bytes = reinterpret_cast<const std::byte*>(&value);
            glb.insert(glb.end(), bytes, bytes + 4);
        };
        u32(0x46546C67); // "glTF"
        u32(2);
        u32(static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + bin.size()));
        u32(static_cast<std::uint32_t>(json.size()));
        u32(0x4E4F534A); // "JSON"
        const auto* text = reinterpret_cast<const std::byte*>(json.data());
        glb.insert(glb.end(), text, text + json.size());
        u32(static_cast<std::uint32_t>(bin.size()));
        u32(0x004E4942); // "BIN"
        glb.insert(glb.end(), bin.begin(), bin.end());
        std::ofstream{ directory / "tile.glb", std::ios::binary }.write(
            reinterpret_cast<const char*>(glb.data()), static_cast<std::streamsize>(glb.size()));
        return directory / "tile.glb";
    }

    class extension_fixture : public avis::tests::runtime_fixture
    {
    protected:
        result<scene::gltf_asset_set>
            load(const std::filesystem::path& path, scene::gltf_extension_handlers handlers = {})
        {
            return threading::sync_wait_result(cache_.load_gltf(path, std::move(handlers)));
        }

        scene::gltf_extension_handlers face_handlers() const
        {
            scene::gltf_extension_handlers handlers;
            add_face_attributes_handler(handlers);
            return handlers;
        }

        scene::asset_cache cache_{ avis::runtime::io_context() };
        const avis::tests::temporary_directory directory_;
    };
} // namespace

TEST_CASE_METHOD(extension_fixture, "glTF AVIS_face_attributes: the handler receives every array", "[scene][gltf]")
{
    for (const bool glb : { false, true })
    {
        INFO((glb ? "glb" : "gltf"));
        tile_description tile;
        tile.glb = glb;
        result<scene::gltf_asset_set> loaded = load(write_tile(directory_.path(), tile), face_handlers());
        REQUIRE(loaded.has_value());
        REQUIRE(loaded->meshes.size() == 1);
        REQUIRE(loaded->extensions.size() == 1); // AVIS_other has no handler

        const std::shared_ptr<const face_attributes> faces =
            loaded->extension<face_attributes>(face_attributes_extension, 0, 0);
        REQUIRE(faces != nullptr);
        CHECK(faces->size() == 2);
        CHECK(faces->classes == tile.classes);
        CHECK(faces->materials == tile.materials);
        CHECK(faces->reflectivity == tile.reflectivity);
        CHECK(faces->flags == tile.flags);
        CHECK_FALSE(faces->filled(0));
        CHECK(faces->filled(1));
        CHECK(faces->changed(1));
        CHECK(faces->reflectivity_of(1) == 77.0f / 255.0f);
        CHECK(loaded->extension<face_attributes>(face_attributes_extension, 0, 1) == nullptr);
        CHECK(loaded->extension<int>(face_attributes_extension, 0, 0) == nullptr);

        // The triangles of the mesh are the extension's: two, in glTF's order
        const scene::versioned_mesh mesh = cache_.current(loaded->meshes[0]);
        REQUIRE(mesh.data != nullptr);
        CHECK(mesh.data->positions.size() == 6); // flat normals: three vertices per triangle
        cache_.release_all(*loaded);
    }
}

TEST_CASE_METHOD(extension_fixture, "glTF extension hook: what a handler is given", "[scene][gltf]")
{
    tile_description tile;
    tile.mode = "5"; // TRIANGLE_STRIP: 4 vertices from 6 indices → 4 triangles
    tile.classes = { 1, 1, 4, 4 };
    tile.materials = { 0, 0, 0, 0 };
    tile.reflectivity = { 1, 2, 3, 4 };
    tile.flags = { 0, 0, 0, 0 };
    const std::filesystem::path file = write_tile(directory_.path(), tile);

    // The handler runs on a parallel worker, where Catch2's assertions aren't safe: it records, the test checks
    struct seen_extension
    {
        std::string name;
        std::string json;
        std::size_t mesh = 99;
        std::size_t primitive = 99;
        scene::mesh_topology topology = scene::mesh_topology::points;
        std::size_t triangle_count = 0;
        result<std::vector<std::uint8_t>> classes;
        result<std::vector<std::uint8_t>> positions;
        bool missing_refused = false;
    };
    std::atomic<int> calls{ 0 };
    seen_extension seen;
    scene::gltf_extension_handlers handlers;
    handlers.add<std::string>(
        "AVIS_other",
        [&](const scene::gltf_primitive_extension& extension) -> result<std::string>
        {
            ++calls;
            seen.name = extension.name;
            seen.json = extension.json;
            seen.mesh = extension.mesh;
            seen.primitive = extension.primitive;
            seen.topology = extension.topology;
            seen.triangle_count = extension.triangle_count;
            seen.classes = extension.accessors->read_u8(2);
            seen.positions = extension.accessors->read_u8(0);
            seen.missing_refused = !extension.accessors->read_u8(99).has_value();
            return std::string{ "seen" };
        });
    CHECK(handlers.contains("AVIS_other"));
    CHECK(handlers.names() == std::vector<std::string>{ "AVIS_other" });

    result<scene::gltf_asset_set> loaded = load(file, handlers);
    REQUIRE(loaded.has_value());
    CHECK(calls == 1);
    CHECK(seen.name == "AVIS_other");
    CHECK(seen.json == R"({"ignored":true})");
    CHECK(seen.mesh == 0);
    CHECK(seen.primitive == 0);
    CHECK(seen.topology == scene::mesh_topology::triangles);
    CHECK(seen.triangle_count == 4);
    REQUIRE(seen.classes.has_value());
    CHECK(*seen.classes == std::vector<std::uint8_t>{ 1, 1, 4, 4 });
    REQUIRE_FALSE(seen.positions.has_value());
    CHECK(scene::is_error(seen.positions.error(), scene::error_kind::gltf_invalid));
    CHECK(seen.missing_refused);
    REQUIRE(loaded->extension<std::string>("AVIS_other", 0, 0) != nullptr);
    CHECK(*loaded->extension<std::string>("AVIS_other", 0, 0) == "seen");

    // Deduplicated with the same handlers: the earlier results, without calling the handler again
    result<scene::gltf_asset_set> again = load(file, handlers);
    REQUIRE(again.has_value());
    CHECK(calls == 1);
    CHECK(again->meshes == loaded->meshes);
    CHECK(again->extension<std::string>("AVIS_other", 0, 0) != nullptr);

    // Without handlers: not the set loaded with them
    result<scene::gltf_asset_set> plain = load(file);
    REQUIRE(plain.has_value());
    CHECK(plain->extensions.empty());
    CHECK(plain->meshes != loaded->meshes);
    cache_.release_all(*loaded);
    cache_.release_all(*again);
    cache_.release_all(*plain);

    // A handler's error fails the load with that error
    scene::gltf_extension_handlers failing;
    failing.add<int>(
        "AVIS_other",
        [](const scene::gltf_primitive_extension&) -> result<int>
        { return std::unexpected(make_error(generic_error_kind::invalid_configuration, "refused")); });
    const result<scene::gltf_asset_set> refused = load(file, failing);
    REQUIRE_FALSE(refused.has_value());
    CHECK(refused.error().code == static_cast<std::int32_t>(generic_error_kind::invalid_configuration));
    CHECK(cache_.statistics().meshes == 0);
}

TEST_CASE_METHOD(
    extension_fixture, "glTF AVIS_face_attributes: bad arrays are face_attributes_invalid", "[scene][gltf]")
{
    struct bad_case
    {
        std::string what;
        tile_description tile;
        std::string message;
    };
    std::vector<bad_case> cases;
    {
        tile_description tile;
        tile.classes = { 1, 4, 5 };
        cases.push_back({ "a count mismatch", tile, "'class' has 3 elements, the primitive has 2 triangles" });
    }
    {
        tile_description tile;
        tile.flags = { 0 };
        cases.push_back({ "a short flags array", tile, "'flags' has 1 elements" });
    }
    {
        tile_description tile;
        tile.classes = { 1, 7 }; // no class 7
        cases.push_back({ "an unknown class", tile, "triangle 1 has the class 7" });
    }
    {
        tile_description tile;
        tile.extension_object = R"({"class":2,"material":3,"reflectivity":4})";
        cases.push_back({ "a missing member", tile, "'flags' is missing" });
    }
    {
        tile_description tile;
        tile.extension_object = R"({"class":0,"material":3,"reflectivity":4,"flags":5})";
        cases.push_back({ "a float accessor", tile, "'class': " });
    }
    {
        tile_description tile;
        tile.extension_object = R"({"class":"two","material":3,"reflectivity":4,"flags":5})";
        cases.push_back({ "a member that isn't an index", tile, "'class' isn't an accessor index" });
    }
    {
        tile_description tile;
        tile.extension_object = R"([2,3,4,5])";
        cases.push_back({ "not an object", tile, "isn't a JSON object" });
    }
    {
        tile_description tile;
        tile.mode = "1"; // LINES
        cases.push_back({ "lines", tile, "doesn't have triangles" });
    }

    for (const bad_case& bad : cases)
    {
        INFO(bad.what);
        const result<scene::gltf_asset_set> loaded = load(write_tile(directory_.path(), bad.tile), face_handlers());
        REQUIRE_FALSE(loaded.has_value());
        CHECK(is_error(loaded.error(), world_asset_error_kind::face_attributes_invalid));
        CHECK_THAT(loaded.error().message, Catch::Matchers::ContainsSubstring(bad.message));
        CHECK_THAT(loaded.error().message, Catch::Matchers::ContainsSubstring("mesh 0, primitive 0"));
        CHECK(cache_.statistics().meshes == 0);
    }

    // A table without kerbs refuses the default tile's kerb face
    const std::array<class_info, 1> roads_only{ {
        { 1, "road", class_group::driving_surface, true, true, false, 0.8, 0.012, 0.1 },
    } };
    const class_table table{ 1, 30.0, roads_only };
    scene::gltf_extension_handlers handlers;
    add_face_attributes_handler(handlers, table);
    const result<scene::gltf_asset_set> refused = load(write_tile(directory_.path(), {}), handlers);
    REQUIRE_FALSE(refused.has_value());
    CHECK(is_error(refused.error(), world_asset_error_kind::face_attributes_invalid));
}

TEST_CASE_METHOD(extension_fixture, "glTF extension hook: unregistered and required extensions", "[scene][gltf]")
{
    // Without a handler the extension is ignored, even with bad arrays
    tile_description bad;
    bad.classes = { 1, 7, 7 };
    result<scene::gltf_asset_set> loaded = load(write_tile(directory_.path(), bad));
    REQUIRE(loaded.has_value());
    CHECK(loaded->extensions.empty());
    cache_.release_all(*loaded);

    // An unknown required extension still fails, with or without handlers
    for (const std::string required : { R"(["AVIS_unknown"])", R"(["AVIS_face_attributes"])" })
    {
        INFO(required);
        tile_description tile;
        tile.extensions_used = R"(["AVIS_face_attributes","AVIS_unknown"])";
        tile.extensions_required = required;
        const result<scene::gltf_asset_set> refused = load(write_tile(directory_.path(), tile), face_handlers());
        REQUIRE_FALSE(refused.has_value());
        CHECK(scene::is_error(refused.error(), scene::error_kind::gltf_unsupported));
    }
}

TEST_CASE("world_asset errors: names and domain", "[world_asset][unit]")
{
    CHECK(to_string(world_asset_error_kind::face_attributes_invalid) == "face_attributes_invalid");
    CHECK(to_string(world_asset_error_kind::unsupported_format_version) == "unsupported_format_version");
    CHECK(std::format("{}", world_asset_error_kind::tile_missing) == "tile_missing");
    const avis::error error = make_error(world_asset_error_kind::hash_mismatch, "x");
    CHECK(error.domain == error_domain::world);
    CHECK(is_error(error, world_asset_error_kind::hash_mismatch));
    CHECK_FALSE(is_error(error, world_asset_error_kind::tile_invalid));
}
