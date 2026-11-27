#ifndef AVIS_DATASET_RIG_H
#define AVIS_DATASET_RIG_H

// The rig of a sequence pack, rig.yaml (docs/design/04-scenario-and-dataset.md §4.8; the Python side is
// tools/data-trace/src/data_trace/canonical/rig.py): per sensor its kind, model and intrinsics, extrinsics to the
// vehicle frame in Avis's convention (x forward, y left, z up; a camera's optical axes only inside its model), time
// source and latency, and kind-specific properties.

#include "avis/error.h"
#include "avis/geo/frames.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace avis::dataset
{
    inline constexpr std::int64_t rig_format_version = 1; // avis_rig

    enum class sensor_kind : std::uint8_t
    {
        camera,
        lidar,
        imu,
        gnss,
        ins,
        wheel_odometry
    };

    enum class time_source : std::uint8_t
    {
        sensor,
        host,
        gnss,
        unknown
    };

    std::string_view to_string(sensor_kind kind) noexcept;
    std::string_view to_string(time_source source) noexcept;

    // A pinhole with Brown–Conrady distortion: radial k1, k2, k3, tangential p1, p2
    struct pinhole_intrinsics
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        double fx = 0.0;
        double fy = 0.0;
        double cx = 0.0;
        double cy = 0.0;
        double k1 = 0.0;
        double k2 = 0.0;
        double p1 = 0.0;
        double p2 = 0.0;
        double k3 = 0.0;
    };

    // Mei's unified model (KITTI-360's fisheyes): mirror xi, distortion k1, k2, p1, p2, projection gamma1, gamma2,
    // u0, v0
    struct mei_intrinsics
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        double xi = 0.0;
        double k1 = 0.0;
        double k2 = 0.0;
        double p1 = 0.0;
        double p2 = 0.0;
        double gamma1 = 0.0;
        double gamma2 = 0.0;
        double u0 = 0.0;
        double v0 = 0.0;
    };

    struct kannala_brandt_intrinsics
    {
        std::uint32_t width = 0;
        std::uint32_t height = 0;
        double fx = 0.0;
        double fy = 0.0;
        double cx = 0.0;
        double cy = 0.0;
        double k1 = 0.0;
        double k2 = 0.0;
        double k3 = 0.0;
        double k4 = 0.0;
    };

    // A camera's intrinsics; monostate for a sensor that isn't a camera
    using intrinsics = std::variant<std::monostate, pinhole_intrinsics, mei_intrinsics, kannala_brandt_intrinsics>;

    struct sensor
    {
        std::string id;
        sensor_kind kind = sensor_kind::camera;
        std::optional<std::string> stream; // the pack's stream of this sensor; empty when it wasn't packed
        std::optional<std::string> model; // a camera's is pinhole, mei or kannala_brandt; others are free text
        dataset::intrinsics intrinsics; // a camera's, by its model
        geo::rigid_transform extrinsics; // sensor → vehicle
        std::map<std::string, double, std::less<>> extrinsics_uncertainty; // optional, as the file names them
        dataset::time_source time_source = dataset::time_source::unknown;
        double latency_s = 0.0;
        // Kind-specific properties (beams, rate_hz, …): each scalar's text, a nested value in YAML flow style
        std::map<std::string, std::string, std::less<>> properties;

        // A property read as a number; empty when it's missing or isn't one
        std::optional<double> number_property(std::string_view name) const;
    };

    struct rig
    {
        // The vehicle frame's notes (origin, imu_in_vehicle, note, …): each scalar's text, a nested value in YAML
        // flow style
        std::map<std::string, std::string, std::less<>> vehicle;
        std::vector<sensor> sensors; // sorted by id, each once

        // nullptr when there's no sensor with the id
        const sensor* find_sensor(std::string_view id) const noexcept;
    };

    // Parses rig.yaml; source names it in messages. Fails with dataset_error_kind::pack_invalid, with the line,
    // column and key path, for YAML that doesn't parse, avis_rig other than 1, a missing or mistyped key, an unknown
    // kind or time source, a rotation that isn't a unit quaternion (within 1e-6) with w ≥ 0, a camera whose model
    // isn't pinhole, mei or kannala_brandt or whose intrinsics aren't exactly its model's, a width or height that
    // isn't a positive integer. Unknown keys are ignored.
    result<rig> parse_rig(std::string_view text, std::string_view source = "rig.yaml");

    // The same from a file; io errors when it can't be read
    result<rig> read_rig(const std::filesystem::path& path);
} // namespace avis::dataset

#endif
