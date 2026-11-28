#include "world/world_catalogue.h"

#include "avis/log.h"
#include "avis/simulation/literals.h"

#include <algorithm>
#include <utility>

namespace avis::world
{
    namespace
    {
        namespace protocol = network::protocol::world;

        // The two enums list the same capabilities in the same order (04a §6.2, 02 §5.2)
        static_assert(
            static_cast<int>(world_asset::pack_capability::reflectivity) ==
            static_cast<int>(protocol::world_capability::reflectivity));

        std::string utf8(const std::filesystem::path& path)
        {
            const std::u8string text = path.generic_u8string();
            return std::string{ reinterpret_cast<const char*>(text.data()), text.size() };
        }
    } // namespace

    protocol::world_entry catalogue_entry(const world_asset::pack_summary& summary)
    {
        protocol::world_entry entry;
        entry.world_id = summary.world_id;
        entry.name = summary.name;
        entry.manifest_hash = simulation::format_hash(summary.manifest_hash);
        for (const geo::cell_id anchor : summary.anchors)
        {
            entry.extent.cells.push_back(anchor.value());
        }
        entry.extent.wgs84_min = { summary.wgs84_min.latitude_deg, summary.wgs84_min.longitude_deg };
        entry.extent.wgs84_max = { summary.wgs84_max.latitude_deg, summary.wgs84_max.longitude_deg };
        for (const world_asset::pack_capability capability : summary.capabilities)
        {
            entry.capabilities.push_back(static_cast<protocol::world_capability>(capability));
        }
        entry.routes = summary.routes;
        entry.spawns = summary.spawns;
        entry.recorded_time = { .start_ns = summary.recorded_time.start_ns, .end_ns = summary.recorded_time.end_ns };
        entry.main_drive = summary.main_drive;
        return entry;
    }

    std::vector<protocol::world_entry> catalogue_of(const world_asset::pack_scan& scan)
    {
        std::vector<protocol::world_entry> entries;
        for (const world_asset::pack_listing& listing : scan.packs)
        {
            if (listing.usable())
            {
                entries.push_back(catalogue_entry(*listing.summary));
            }
        }
        return entries;
    }

    std::vector<world_location> locations_of(const world_asset::pack_scan& scan)
    {
        std::vector<world_location> locations;
        for (const world_asset::pack_listing& listing : scan.packs)
        {
            if (listing.usable() &&
                std::ranges::find(locations, listing.summary->world_id, &world_location::world_id) == locations.end())
            {
                locations.push_back({ .world_id = listing.summary->world_id, .directory = listing.directory });
            }
        }
        return locations;
    }

    scanned_worlds scan_catalogue(const std::span<const std::filesystem::path> roots)
    {
        const auto log = log::get("world");
        const world_asset::pack_scan scan = world_asset::scan_roots(roots);
        for (const error& failure : scan.root_errors)
        {
            log->warn("worlds.roots: {}", failure.message);
        }
        for (const world_asset::pack_listing& listing : scan.packs)
        {
            if (listing.usable())
            {
                log->info("world '{}' in {}", listing.summary->world_id, utf8(listing.directory));
            }
            else if (listing.problem)
            {
                log->warn("the pack in {} can't be served: {}", utf8(listing.directory), listing.problem->message);
            }
        }
        return { .catalogue = catalogue_of(scan), .locations = locations_of(scan) };
    }
} // namespace avis::world
