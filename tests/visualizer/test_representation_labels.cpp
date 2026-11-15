// The scene representation's labels (docs/tasks/12-visualizer.md §12.10): the font atlas's metrics and files, the
// layout of a label into glyph quads with kerning, rebuilds throttled to one per 250 ms per label, the nearest
// maximum_count labels kept, labels per category from the templates, and, on the renderer fixture, a label drawn at a
// constant pixel size and culled beyond its maximum view distance.

#include "helpers/renderer_fixture.h"
#include "loading/font_atlas_loading.h"
#include "rendering/view.h"
#include "representation/font_atlas.h"
#include "representation/label_representation.h"
#include "representation/presentation_state.h"
#include "representation/representation_system.h"

#include "avis/scene/assets/asset_cache.h"
#include "avis/scene/assets/mesh_builder.h"
#include "avis/scene/components/driver.h"
#include "avis/scene/components/identity.h"
#include "avis/scene/components/rendering.h"
#include "avis/scene/components/vehicle.h"
#include "avis/scene/components/viewing.h"
#include "avis/scene/scene.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <vector>

using avis::result;
namespace representation = avis::visualizer::representation;
namespace rendering = avis::visualizer::rendering;
namespace scene = avis::scene;
using namespace avis::scene::components;
using namespace std::chrono_literals;
using Catch::Approx;

namespace
{
    constexpr scene::object_id driver_id(const std::uint64_t index) noexcept
    {
        return (std::uint64_t{ 1 } << 56) | index;
    }

    const std::filesystem::path font_base = std::filesystem::path{ AVIS_TEST_FONT_DIRECTORY } / "labels";

    // Glyphs with round numbers: every glyph 6 px wide at a pixel height of 10, ink 4 × 7 above the baseline after a
    // 1 px bearing, 'c' kerned by −1 before 'a'
    representation::font_metrics test_metrics()
    {
        representation::font_metrics metrics;
        metrics.pixel_height = 10.0f;
        metrics.ascender = 9.0f;
        metrics.descender = -3.0f;
        metrics.line_height = 12.0f;
        metrics.width = 64;
        metrics.height = 64;
        metrics.solid = { 0.0f, 0.0f, 0.0625f, 0.0625f };
        float u = 0.125f;
        for (const char32_t codepoint : U"car1042H?")
        {
            if (codepoint == 0)
            {
                break;
            }
            metrics.glyphs[codepoint] = { .advance = 6.0f,
                                          .bearing = { 1.0f, 7.0f },
                                          .size = { 4.0f, 7.0f },
                                          .uv = { u, 0.0f, u + 0.0625f, 0.125f } };
            u += 0.0625f;
        }
        metrics.glyphs[U' '] = { .advance = 3.0f };
        metrics.kerning_pairs[(std::uint64_t{ U'c' } << 32) | U'a'] = -1.0f;
        return metrics;
    }

    // The quads of a layout: [minimum x, minimum y, maximum x, maximum y] per four vertices
    std::vector<Eigen::Vector4f> quads(const scene::mesh_data& mesh)
    {
        REQUIRE(mesh.positions.size() % 4 == 0);
        std::vector<Eigen::Vector4f> found;
        for (std::size_t first = 0; first < mesh.positions.size(); first += 4)
        {
            Eigen::Vector2f minimum = mesh.positions[first].head<2>();
            Eigen::Vector2f maximum = minimum;
            for (std::size_t corner = 1; corner < 4; ++corner)
            {
                minimum = minimum.cwiseMin(mesh.positions[first + corner].head<2>());
                maximum = maximum.cwiseMax(mesh.positions[first + corner].head<2>());
            }
            found.emplace_back(minimum.x(), minimum.y(), maximum.x(), maximum.y());
        }
        return found;
    }

    struct label_fixture
    {
        explicit label_fixture(std::shared_ptr<const representation::font_atlas> font = load_font())
        {
            result<std::unique_ptr<representation::representation_system>> created =
                representation::representation_system::create(
                    assets, { .font = std::move(font), .clock = [this] { return now; } });
            REQUIRE(created);
            system = std::move(*created);
            state.grid = false;
            state.axes_gizmo = false;
        }

        static std::shared_ptr<const representation::font_atlas> load_font()
        {
            result<representation::font_atlas> atlas = avis::visualizer::loading::load_font_atlas(font_base, 1.0f);
            REQUIRE(atlas);
            return std::make_shared<const representation::font_atlas>(std::move(*atlas));
        }

        void update()
        {
            world.update_world_transforms();
            system->update(world, state, {});
            world.update_world_transforms();
        }

        scene::entity
            add(const std::uint64_t index,
                const scene::entity_category category,
                const Eigen::Vector3f& position = Eigen::Vector3f::Zero())
        {
            scene::transform local;
            local.position = position;
            const result<scene::entity> created = world.create_entity(
                { .id = driver_id(index), .name = std::format("car {}", index), .category = category, .local = local });
            REQUIRE(created);
            world.registry().emplace<driver_entity>(*created, driver_entity{ .category = category });
            return *created;
        }

        const representation::label_representation& labels() const
        {
            return system->labels();
        }

        scene::entity helper(const scene::entity owner) const
        {
            return labels().helper(owner);
        }

        std::uint64_t mesh_version(const scene::entity owner) const
        {
            const scene::entity found = helper(owner);
            REQUIRE(world.alive(found));
            return assets.current(world.registry().get<mesh>(found).asset).version;
        }

        bool shown(const scene::entity owner) const
        {
            const scene::entity found = helper(owner);
            REQUIRE(world.alive(found));
            return static_cast<bool>(
                world.registry().get<render_options>(found).flags & scene::instance_flags::visible);
        }

        scene::asset_cache assets;
        scene::scene world{ assets };
        std::unique_ptr<representation::representation_system> system;
        representation::presentation_state state = representation::presentation_state::from_settings({});
        std::chrono::steady_clock::time_point now{ 1h };
    };
} // namespace

TEST_CASE("the checked-in font atlas parses, covers its glyph set and loads at both scales", "[visualizer][unit]")
{
    for (const float device_pixel_ratio : { 1.0f, 1.5f, 2.0f })
    {
        INFO("device pixel ratio " << device_pixel_ratio);
        result<representation::font_atlas> atlas =
            avis::visualizer::loading::load_font_atlas(font_base, device_pixel_ratio);
        REQUIRE(atlas);
        const float scale = device_pixel_ratio > avis::visualizer::loading::high_dpi_threshold ? 2.0f : 1.0f;
        CHECK(atlas->scale == scale);
        CHECK(atlas->texture.width == static_cast<std::uint32_t>(atlas->metrics.width * scale));
        CHECK(atlas->texture.height == static_cast<std::uint32_t>(atlas->metrics.height * scale));
        CHECK(atlas->texture.mips.size() == 1);
        CHECK_FALSE(atlas->texture.generate_mips);
        CHECK(atlas->texture.format == scene::texture_format::rgba8_srgb);

        const representation::font_metrics& metrics = atlas->metrics;
        CHECK(metrics.pixel_height == 14.0f);
        CHECK(metrics.ascender > 0.0f);
        CHECK(metrics.descender < 0.0f);
        // Latin-1 and the en dash, which format_label writes for a missing value
        for (char32_t codepoint = 0x20; codepoint < 0x7F; ++codepoint)
        {
            CHECK(metrics.find(codepoint) != nullptr);
        }
        for (char32_t codepoint = 0xA0; codepoint <= 0xFF; ++codepoint)
        {
            CHECK(metrics.find(codepoint) != nullptr);
        }
        CHECK(metrics.find(U'–') != nullptr);
        CHECK(metrics.kerning(U'A', U'V') < 0.0f);
        CHECK(metrics.kerning(U'1', U'0') == 0.0f);
    }
}

TEST_CASE("font metrics: errors name the key path and position", "[visualizer][unit]")
{
    const std::string valid = R"({
 "avis_font_atlas": 1, "pixel_height": 10, "ascender": 9, "descender": -3, "line_height": 12,
 "width": 64, "height": 64, "solid": [0, 0, 0.1, 0.1],
 "glyphs": [
  {"codepoint": 65, "advance": 6, "bearing": [1, 7], "size": [4, 7], "uv": [0.1, 0, 0.2, 0.1]}
 ],
 "kerning": []
})";
    const result<representation::font_metrics> parsed =
        avis::visualizer::loading::parse_font_metrics(valid, "labels.json");
    REQUIRE(parsed);
    REQUIRE(parsed->find(U'A') != nullptr);
    CHECK(parsed->find(U'A')->advance == 6.0f);

    const auto fails_with = [](const std::string& text, const std::string& expected)
    {
        const result<representation::font_metrics> failed =
            avis::visualizer::loading::parse_font_metrics(text, "labels.json");
        REQUIRE_FALSE(failed);
        CHECK(failed.error().domain == avis::error_domain::parse);
        CHECK_THAT(failed.error().message, Catch::Matchers::ContainsSubstring(expected));
    };
    std::string bad_uv = valid;
    bad_uv.replace(bad_uv.find("[0.1, 0, 0.2, 0.1]"), 18, "[0.1, 0, 1.2, 0.1]");
    fails_with(bad_uv, "labels.json:5:");
    fails_with(bad_uv, "glyphs[0].uv: expected a uv rectangle");

    std::string twice = valid;
    twice.replace(
        twice.find("\n ],"),
        4,
        ",\n  {\"codepoint\": 65, \"advance\": 6, \"bearing\": [1, 7], \"size\": [4, 7], \"uv\": [0, 0, 0, 0]}\n ],");
    fails_with(twice, "glyphs[1].codepoint: U+0041 is listed twice");

    std::string newer = valid;
    newer.replace(newer.find("\"avis_font_atlas\": 1"), 20, "\"avis_font_atlas\": 2");
    fails_with(newer, "avis_font_atlas: expected format 1");

    std::string unknown_pair = valid;
    unknown_pair.replace(unknown_pair.find("\"kerning\": []"), 13, "\"kerning\": [[65, 66, -1]]");
    fails_with(unknown_pair, "kerning[0]: expected a pair of the atlas's glyphs");

    fails_with("{ \"avis_font_atlas\": 1 }", "missing");

    const result<representation::font_atlas> missing =
        avis::visualizer::loading::load_font_atlas(std::filesystem::path{ AVIS_TEST_FONT_DIRECTORY } / "missing", 1.0f);
    REQUIRE_FALSE(missing);
    CHECK(missing.error().domain == avis::error_domain::io);
    CHECK_THAT(missing.error().message, Catch::Matchers::ContainsSubstring("missing.json"));
}

TEST_CASE("UTF-8 decoding replaces invalid sequences", "[visualizer][unit]")
{
    CHECK(representation::decode_utf8("car · 8.3 m/s") == U"car · 8.3 m/s");
    CHECK(representation::decode_utf8("–±°") == U"–±°");
    CHECK(
        representation::decode_utf8(
            "a\xFF"
            "b") == U"a�b");
    CHECK(representation::decode_utf8("\xE2\x80") == U"��"); // truncated
    CHECK(representation::decode_utf8("\xC0\xAF") == U"��"); // overlong
}

TEST_CASE("a label is laid out into glyph quads with the metrics and kerning, on a background", "[visualizer][unit]")
{
    const representation::font_metrics metrics = test_metrics();
    label_style style;
    style.pixel_height = 20.0f; // twice the metrics' size

    result<scene::mesh_data> laid_out = representation::layout_label(metrics, "car 1042", style);
    REQUIRE(laid_out);
    CHECK(laid_out->topology == scene::mesh_topology::triangles);
    CHECK(laid_out->attributes == (scene::vertex_attribute::uv0 | scene::vertex_attribute::color0));

    // Seven glyphs have ink (the space only advances), after the background
    const std::vector<Eigen::Vector4f> found = quads(*laid_out);
    REQUIRE(found.size() == 8);
    CHECK(laid_out->indices.size() == 8 * 6);

    // Pens at scale 2: c 0, a 12 − 2 (kerning) = 10, r 22, space 34, 1 40, 0 52, 4 64, 2 76; width 88, centred
    const float left = -44.0f;
    const float pens[] = { 0.0f, 10.0f, 22.0f, 40.0f, 52.0f, 64.0f, 76.0f };
    const float baseline = 2.0f * representation::label_padding_y + 6.0f; // the padding, then the descender
    for (std::size_t index = 0; index < 7; ++index)
    {
        INFO("glyph " << index);
        const Eigen::Vector4f& quad = found[index + 1];
        CHECK(quad[0] == Approx(left + pens[index] + 2.0f));
        CHECK(quad[2] == Approx(left + pens[index] + 10.0f));
        CHECK(quad[1] == Approx(baseline));
        CHECK(quad[3] == Approx(baseline + 14.0f));
    }

    // The background: the text plus the padding, from the anchor up to the cap height ('H') plus the padding
    const Eigen::Vector4f& background = found.front();
    CHECK(background[0] == Approx(left - 2.0f * representation::label_padding_x));
    CHECK(background[2] == Approx(-left + 2.0f * representation::label_padding_x));
    CHECK(background[1] == Approx(0.0f));
    CHECK(background[3] == Approx(baseline + 14.0f + 2.0f * representation::label_padding_y));

    // Colours: the background's, then the text's
    CHECK(laid_out->color0.front() == std::array<std::uint8_t, 4>{ 0, 0, 0, 128 });
    CHECK(laid_out->color0.back() == std::array<std::uint8_t, 4>{ 255, 255, 255, 255 });

    // The pixel offset moves everything; no background and an unknown character ('?' stands in)
    style.background.alpha = 0.0f;
    result<scene::mesh_data> moved = representation::layout_label(metrics, "c一", style, { 5.0f, -3.0f });
    REQUIRE(moved);
    const std::vector<Eigen::Vector4f> moved_quads = quads(*moved);
    REQUIRE(moved_quads.size() == 2);
    CHECK(moved_quads[0][0] == Approx(-12.0f + 2.0f + 5.0f));
    CHECK(moved_quads[1][1] == Approx(baseline - 3.0f));
    CHECK_FALSE(representation::layout_label(metrics, " ", style));
}

TEST_CASE("the checked-in atlas lays out 'car 1042' by its advances", "[visualizer][unit]")
{
    const std::shared_ptr<const representation::font_atlas> font = label_fixture::load_font();
    const representation::font_metrics& metrics = font->metrics;
    const label_style style; // 14 px, the atlas's own size
    result<scene::mesh_data> laid_out = representation::layout_label(metrics, "car 1042", style);
    REQUIRE(laid_out);
    const std::vector<Eigen::Vector4f> found = quads(*laid_out);
    REQUIRE(found.size() == 8);

    float width = 0.0f;
    const std::u32string text = U"car 1042";
    for (std::size_t index = 0; index < text.size(); ++index)
    {
        width += metrics.find(text[index])->advance;
        if (index + 1 < text.size())
        {
            width += metrics.kerning(text[index], text[index + 1]);
        }
    }
    CHECK(found.front()[2] - found.front()[0] == Approx(width + 2.0f * representation::label_padding_x));
    // Each glyph quad has its metrics' size, and the uv rectangle of its glyph
    const std::u32string inked = U"car1042";
    for (std::size_t index = 0; index < inked.size(); ++index)
    {
        const representation::glyph_metrics* glyph = metrics.find(inked[index]);
        CHECK(found[index + 1][2] - found[index + 1][0] == Approx(glyph->size.x()));
        CHECK(found[index + 1][3] - found[index + 1][1] == Approx(glyph->size.y()));
    }
}

TEST_CASE("labels are added per category from the templates, above the display shape", "[visualizer][unit]")
{
    label_fixture fixture;
    const scene::entity object = fixture.add(1, scene::entity_category::object);
    fixture.world.registry().emplace<display_shape>(
        object, display_shape{ .shape = shape_kind::box, .extent = { 4.0f, 2.0f, 1.5f } });
    const scene::entity sensor = fixture.add(2, scene::entity_category::sensor);
    fixture.world.registry().get_or_emplace<properties>(object).set("perception.speed", 8.3, "m/s");
    fixture.update();

    // object: "{name} · {property:perception.speed:.1f}"; sensor: "" (no label)
    REQUIRE(fixture.world.registry().all_of<label>(object));
    CHECK_FALSE(fixture.world.registry().all_of<label>(sensor));
    CHECK(fixture.helper(sensor) == entt::null);
    CHECK(fixture.labels().shown_text(object) == "car 1 · 8.3 m/s");

    const scene::entity helper = fixture.helper(object);
    REQUIRE(fixture.world.alive(helper));
    CHECK(fixture.world.registry().get<represents>(helper).owner == object);
    CHECK(fixture.world.local(helper).position.isApprox(Eigen::Vector3f{ 0.0f, 0.0f, 0.75f + 0.3f }));
    const render_options& options = fixture.world.registry().get<render_options>(helper);
    CHECK(options.layer == scene::draw_layer::overlay_on_top);
    CHECK(options.layer_priority == representation::label_representation::layer_priority);
    CHECK(options.maximum_view_distance == 80.0f);
    CHECK(static_cast<bool>(options.flags & scene::instance_flags::screen_aligned));
    CHECK(static_cast<bool>(options.flags & scene::instance_flags::visible));
    CHECK_FALSE(static_cast<bool>(options.flags & scene::instance_flags::pickable));
    CHECK_FALSE(static_cast<bool>(options.flags & scene::instance_flags::casts_shadows));
    CHECK(fixture.world.registry().get<material>(helper).materials.front() == fixture.labels().material());
    CHECK(fixture.world.statistics().labels == 1);

    // An empty template adds no label either
    fixture.state.representation.labels.templates[static_cast<std::size_t>(scene::entity_category::object)] = "";
    fixture.update();
    CHECK_FALSE(fixture.world.registry().all_of<label>(object));
    CHECK_FALSE(fixture.world.alive(helper));
    CHECK(fixture.labels().size() == 0);

    // The View menu's toggle per category
    fixture.state = representation::presentation_state::from_settings({});
    fixture.state.grid = false;
    fixture.state.axes_gizmo = false;
    fixture.state.labels[static_cast<std::size_t>(scene::entity_category::object)] = false;
    fixture.update();
    CHECK_FALSE(fixture.world.registry().all_of<label>(object));
    fixture.state.labels[static_cast<std::size_t>(scene::entity_category::object)] = true;
    fixture.update();
    CHECK(fixture.world.registry().all_of<label>(object));

    // Destroying the entity releases the label's mesh
    const std::uint32_t meshes = fixture.assets.statistics().meshes;
    static_cast<void>(fixture.world.destroy_entity(object));
    fixture.update();
    CHECK(fixture.labels().size() == 0);
    CHECK(fixture.assets.statistics().meshes == meshes - 1);
}

TEST_CASE("label rebuilds are throttled to one per 250 ms, and an unchanged text never rebuilds", "[visualizer][unit]")
{
    label_fixture fixture;
    const scene::entity object = fixture.add(1, scene::entity_category::object);
    properties& values = fixture.world.registry().get_or_emplace<properties>(object);
    values.set("perception.speed", 0.0, "m/s");
    fixture.update();
    const std::uint64_t first = fixture.mesh_version(object);
    const std::size_t builds = fixture.labels().builds();

    // Unchanged: no new version, nothing due
    for (int tick = 0; tick < 10; ++tick)
    {
        fixture.now += 100ms;
        fixture.update();
    }
    CHECK(fixture.mesh_version(object) == first);
    CHECK(fixture.labels().builds() == builds);
    CHECK_FALSE(fixture.system->next_due());

    // A speed changing every 100 ms for 2 s: at most one rebuild per 250 ms
    std::vector<std::chrono::steady_clock::time_point> rebuilt;
    std::uint64_t version = first;
    for (int tick = 1; tick <= 20; ++tick)
    {
        fixture.now += 100ms;
        fixture.world.registry().patch<properties>(
            object, [tick](properties& value) { value.set("perception.speed", tick * 0.5, "m/s"); });
        fixture.update();
        if (const std::uint64_t current = fixture.mesh_version(object); current != version)
        {
            version = current;
            rebuilt.push_back(fixture.now);
        }
    }
    REQUIRE(rebuilt.size() >= 2);
    CHECK(rebuilt.size() <= 2000 / 250);
    for (std::size_t index = 1; index < rebuilt.size(); ++index)
    {
        CHECK(rebuilt[index] - rebuilt[index - 1] >= 250ms);
    }

    // The last text waits; next_due says when, and an update then shows it without a property change
    const std::optional<std::chrono::steady_clock::time_point> due = fixture.system->next_due();
    REQUIRE(due);
    CHECK(fixture.labels().shown_text(object) != "car 1 · 10.0 m/s");
    fixture.now = *due;
    fixture.update();
    CHECK(fixture.labels().shown_text(object) == "car 1 · 10.0 m/s");
    CHECK_FALSE(fixture.system->next_due());
}

TEST_CASE("with 300 labelled objects and maximum_count 200, the 200 nearest are visible", "[visualizer][unit]")
{
    label_fixture fixture;
    fixture.state.representation.labels.maximum_count = 200;

    // The primary vehicle at x = 1000; objects from x = 700 to 1299, every other metre, so their distances differ
    const scene::entity ego = fixture.add(1000, scene::entity_category::vehicle, { 1000.0f, 0.0f, 0.0f });
    fixture.world.registry().emplace<vehicle>(ego, vehicle{ .primary = true });
    fixture.state.labels[static_cast<std::size_t>(scene::entity_category::vehicle)] = false;
    std::vector<scene::entity> objects;
    for (std::uint64_t index = 0; index < 300; ++index)
    {
        objects.push_back(fixture.add(
            index, scene::entity_category::object, { 700.0f + 2.0f * static_cast<float>(index), 0.0f, 0.0f }));
    }
    fixture.update();
    REQUIRE(fixture.labels().size() == 300);

    std::size_t visible = 0;
    for (std::size_t index = 0; index < objects.size(); ++index)
    {
        const float distance = std::abs(700.0f + 2.0f * static_cast<float>(index) - 1000.0f);
        INFO("object " << index << " at " << distance << " m");
        const bool shown = fixture.shown(objects[index]);
        visible += shown ? 1 : 0;
        // 0 to 198 m makes 199; of the two at 200 m, the lower id wins the tie
        CHECK(shown == (distance < 200.0f || index == 50));
    }
    CHECK(visible == 200);

    // Moving the vehicle moves the window
    fixture.world.set_local(ego, { .position = { 700.0f, 0.0f, 0.0f } });
    fixture.update();
    CHECK(fixture.shown(objects.front()));
    CHECK_FALSE(fixture.shown(objects.back()));
}

TEST_CASE("without a font, nothing is labelled", "[visualizer][unit]")
{
    label_fixture fixture{ nullptr };
    const scene::entity object = fixture.add(1, scene::entity_category::object);
    fixture.update();
    CHECK_FALSE(fixture.labels().has_font());
    CHECK_FALSE(fixture.world.registry().all_of<label>(object));
    CHECK(fixture.labels().size() == 0);
}

TEST_CASE("a label renders at a constant pixel height and isn't drawn beyond its view distance", "[visualizer]")
{
    avis::tests::renderer_fixture_options options;
    options.settings.exposure.mode = rendering::exposure_mode::manual;
    options.settings.exposure.ev100 = -std::log2(1.2f);
    avis::tests::renderer_fixture fixture{ options };
    fixture.renderer->set_environment_override(Eigen::Vector3f::Zero());
    rendering::ambient_occlusion_settings no_ao = fixture.renderer->ao_parameters();
    no_ao.intensity = 0.0f;
    fixture.renderer->set_ao_parameters(no_ao);
    rendering::view_description view = fixture.view();
    view.options.taa = false;

    result<std::unique_ptr<representation::representation_system>> created =
        representation::representation_system::create(fixture.assets, { .font = label_fixture::load_font() });
    REQUIRE(created);
    const std::unique_ptr<representation::representation_system> system = std::move(*created);
    representation::presentation_state state = representation::presentation_state::from_settings({});
    state.grid = false;
    state.axes_gizmo = false;

    // A label with an opaque green background, on an entity the representation didn't label itself
    const result<scene::entity> labelled = fixture.world.create_entity(
        { .id = driver_id(1), .name = "car 1042", .category = scene::entity_category::object });
    REQUIRE(labelled);
    label component;
    component.text_template = "{name}";
    component.style.background = { 0.0f, 1.0f, 0.0f, 1.0f };
    component.style.maximum_view_distance = 80.0f;
    fixture.world.registry().emplace<label>(*labelled, component);

    struct box
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        std::size_t count = 0;
    };
    const auto measure = [&](const float distance)
    {
        fixture.world.set_local(*labelled, { .position = { 0.0f, 0.0f, -distance } });
        fixture.world.update_world_transforms();
        system->update(fixture.world, state, {});
        fixture.publish();
        const avis::tests::rgba8_image image = fixture.render_and_read({ &view, 1 }).front();
        std::uint32_t left = image.width;
        std::uint32_t right = 0;
        std::uint32_t top = image.height;
        std::uint32_t bottom = 0;
        box found;
        for (std::uint32_t y = 0; y < image.height; ++y)
        {
            for (std::uint32_t x = 0; x < image.width; ++x)
            {
                const auto pixel = image.at(x, y);
                if (pixel[1] > 128) // the background, or a glyph on it
                {
                    ++found.count;
                    left = std::min(left, x);
                    right = std::max(right, x);
                    top = std::min(top, y);
                    bottom = std::max(bottom, y);
                }
            }
        }
        if (found.count != 0)
        {
            found.width = right - left + 1;
            found.height = bottom - top + 1;
        }
        return found;
    };

    const box near_box = measure(5.0f);
    const box far_box = measure(50.0f);
    INFO(
        "at 5 m " << near_box.width << " x " << near_box.height << ", at 50 m " << far_box.width << " x "
                  << far_box.height);
    // The background's height: padding, descender, cap height, padding (about 18 px at 14 px)
    CHECK(near_box.height >= 16);
    CHECK(near_box.height <= 20);
    CHECK(near_box.width > 40);
    CHECK(far_box.width == near_box.width);
    CHECK(far_box.height == near_box.height);
    CHECK(far_box.count == near_box.count);

    // Beyond maximum_view_distance it isn't drawn
    CHECK(measure(100.0f).count == 0);
}
