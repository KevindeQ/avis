#ifndef AVIS_LIB_DATASET_YAML_TEXT_H
#define AVIS_LIB_DATASET_YAML_TEXT_H

// Private to avis::dataset: a sequence pack's YAML files read as text, and free-form mappings kept as text

#include "avis/error.h"
#include "avis/io/mapped_file.h"

#include <yaml-cpp/yaml.h>

#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <utility>

namespace avis::dataset::detail
{
    // The file's bytes as text, through a memory mapping
    inline result<std::string> read_text(const std::filesystem::path& path)
    {
        result<io::mapped_file> mapping = io::mapped_file::open(path);
        if (!mapping)
        {
            return std::unexpected(std::move(mapping.error()));
        }
        const auto bytes = mapping->bytes();
        return std::string{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
    }

    // A scalar's text, or a nested value in YAML flow style
    inline std::string flow_text(const YAML::Node& node)
    {
        if (node.IsScalar())
        {
            return node.Scalar();
        }
        YAML::Emitter emitter;
        emitter << YAML::Flow << node;
        return emitter.c_str();
    }

    // A mapping's entries as text, by key
    inline std::map<std::string, std::string, std::less<>> flow_texts(const YAML::Node& map)
    {
        std::map<std::string, std::string, std::less<>> texts;
        for (const auto& item : map)
        {
            texts[flow_text(item.first)] = flow_text(item.second);
        }
        return texts;
    }
} // namespace avis::dataset::detail

#endif
