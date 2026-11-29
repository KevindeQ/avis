#ifndef AVIS_DRIVER_HOST_MODEL_PARAMETER_NODE_H
#define AVIS_DRIVER_HOST_MODEL_PARAMETER_NODE_H

// A model's parameters (docs/design/05a-driver-host.md §4): a read-only view of the host setup's block with the
// schema's defaults filled in (simulation::parameter_validation::effective_yaml). Models read it with typed getters and
// include no yaml-cpp. Paths are dotted ("pid.kp").
//
// The host has validated the block against the model's own schema, so a getter that doesn't find its value is a mistake
// in the model: it throws parameter_error with the path, which the host reports as it does any exception of a model.

#include "avis/error.h"

#include <Eigen/Core>

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace avis::driver_host::model
{
    class parameter_error : public std::runtime_error
    {
    public:
        using std::runtime_error::runtime_error;
    };

    class parameter_node
    {
    public:
        // Without parameters
        parameter_node();

        // A map as YAML text, or an empty text for no parameters. Fails with error_domain::parse.
        static result<parameter_node> parse(std::string_view yaml_text);

        bool contains(std::string_view path) const noexcept;

        // The map's keys in their order
        std::vector<std::string> keys() const;

        // The map at `path`, sharing this one's values
        parameter_node map(std::string_view path) const;

        // Numbers as the schema reads them (15.7): no hexadecimal, no infinities
        double number(std::string_view path) const;
        std::int64_t integer(std::string_view path) const;
        bool boolean(std::string_view path) const;
        std::string text(std::string_view path) const; // an enum's value too
        Eigen::Vector3d vector3(std::string_view path) const;

        // Lists
        std::vector<double> numbers(std::string_view path) const;
        std::vector<std::int64_t> integers(std::string_view path) const;
        std::vector<bool> booleans(std::string_view path) const;
        std::vector<std::string> texts(std::string_view path) const;

    private:
        struct value;
        parameter_node(std::shared_ptr<const value> node, std::string path) noexcept;

        const value* find(std::string_view path) const noexcept;
        const value& at(std::string_view path) const;
        std::string full_path(std::string_view path) const;

        std::shared_ptr<const value> node_; // a map
        std::string path_; // of the root's, for messages
    };
} // namespace avis::driver_host::model

#endif
