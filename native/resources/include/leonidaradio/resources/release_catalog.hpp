#pragma once

#include "leonidaradio/resources/subtitle_pack.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace leonidaradio::resources {

enum class ReleaseCatalogError {
    none,
    invalid_input,
    invalid_json,
    invalid_schema,
};

struct ReleaseAsset {
    std::string filename;
    std::string url;
    std::string sha256;
    std::uintmax_t bytes = 0;
};

struct ReleasePack {
    std::string locale;
    std::string subtitle_revision;
    ReleaseAsset bundle;
    std::map<std::string, ExpectedIdentity> expected_by_resource;
};

struct ReleaseCatalog {
    std::string repository;
    std::string release_tag;
    std::vector<ReleasePack> packs;
};

[[nodiscard]] ReleaseCatalogError parse_release_catalog(
    const std::string& json_text,
    ReleaseCatalog& out);

[[nodiscard]] std::optional<ReleasePack> find_release_pack(
    const ReleaseCatalog& catalog,
    const std::string& locale);

}  // namespace leonidaradio::resources
