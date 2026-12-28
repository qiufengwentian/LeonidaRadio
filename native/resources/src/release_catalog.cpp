#include "leonidaradio/resources/release_catalog.hpp"

#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace leonidaradio::resources {

namespace {

bool is_lowercase_sha256(std::string_view value) {
    if (value.size() != 64) {
        return false;
    }
    for (const char character : value) {
        const bool hex = (character >= '0' && character <= '9') ||
                         (character >= 'a' && character <= 'f');
        if (!hex) {
            return false;
        }
    }
    return true;
}

bool is_allowed_locale(std::string_view locale) {
    if (locale.empty()) {
        return false;
    }
    for (const char character : locale) {
        const bool allowed =
            (character >= 'a' && character <= 'z') ||
            (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9') ||
            character == '-' || character == '_';
        if (!allowed) {
            return false;
        }
    }
    return true;
}

bool is_allowed_url(std::string_view url) {
    if (url.rfind("https://", 0) != 0 && url.rfind("http://127.0.0.1:", 0) != 0) {
        return false;
    }
    for (const char character : url) {
        if (character <= ' ' || character == 0x7f) {
            return false;
        }
    }
    return true;
}

bool parse_bundle(const JsonValue& value, ReleaseAsset& out) {
    if (value.kind != JsonKind::object) {
        return false;
    }
    std::int64_t bytes = 0;
    if (!parse_string_field(value, "filename", out.filename) || out.filename.empty() ||
        !parse_string_field(value, "url", out.url) || !is_allowed_url(out.url) ||
        !parse_string_field(value, "sha256", out.sha256) ||
        !is_lowercase_sha256(out.sha256) ||
        !parse_integer_field(value, "bytes", bytes) || bytes <= 0) {
        return false;
    }
    out.bytes = static_cast<std::uintmax_t>(bytes);
    return true;
}

}  // namespace

ReleaseCatalogError parse_release_catalog(const std::string& json_text, ReleaseCatalog& out) {
    out = ReleaseCatalog{};
    JsonValue root;
    if (!JsonParser(json_text).parse(root) || root.kind != JsonKind::object) {
        return ReleaseCatalogError::invalid_json;
    }
    std::int64_t schema_version = 0;
    if (!parse_integer_field(root, "schema_version", schema_version) ||
        schema_version != 1 ||
        !parse_string_field(root, "repository", out.repository) ||
        out.repository.empty() ||
        !parse_string_field(root, "release_tag", out.release_tag) ||
        out.release_tag.empty()) {
        return ReleaseCatalogError::invalid_schema;
    }
    const auto packs = root.object.find("packs");
    if (packs == root.object.end() || packs->second.kind != JsonKind::array ||
        packs->second.array.empty()) {
        return ReleaseCatalogError::invalid_schema;
    }
    struct BundleInfo {
        std::string sha256;
        std::string filename;
        std::uintmax_t bytes = 0;
    };
    std::map<std::string, BundleInfo> bundle_urls;
    for (const JsonValue& entry : packs->second.array) {
        if (entry.kind != JsonKind::object) {
            return ReleaseCatalogError::invalid_schema;
        }
        ReleasePack pack;
        std::string resource_id;
        std::string native_name;
        std::string audio_revision;
        const auto bundle = entry.object.find("bundle_zip");
        if (bundle == entry.object.end() ||
            !parse_string_field(entry, "locale", pack.locale) ||
            !is_allowed_locale(pack.locale) ||
            !parse_string_field(entry, "native_name", native_name) ||
            native_name.empty() ||
            !parse_string_field(entry, "resource_id", resource_id) ||
            resource_id.empty() ||
            !parse_string_field(entry, "audio_revision", audio_revision) ||
            audio_revision.empty() ||
            !parse_string_field(entry, "subtitle_revision", pack.subtitle_revision) ||
            pack.subtitle_revision.empty() ||
            !parse_bundle(bundle->second, pack.bundle)) {
            return ReleaseCatalogError::invalid_schema;
        }
        const auto previous = bundle_urls.find(pack.bundle.url);
        if (previous != bundle_urls.end()) {
            if (previous->second.sha256 != pack.bundle.sha256 ||
                previous->second.filename != pack.bundle.filename ||
                previous->second.bytes != pack.bundle.bytes) {
                return ReleaseCatalogError::invalid_schema;
            }
        } else {
            bundle_urls.emplace(pack.bundle.url,
                                BundleInfo{pack.bundle.sha256, pack.bundle.filename,
                                           pack.bundle.bytes});
        }
        const auto identity = ExpectedIdentity{resource_id, audio_revision};
        const auto existing = pack.expected_by_resource.find(resource_id);
        if (existing != pack.expected_by_resource.end()) {
            if (existing->second.audio_revision != audio_revision) {
                return ReleaseCatalogError::invalid_schema;
            }
        } else {
            pack.expected_by_resource.emplace(resource_id, identity);
        }
        out.packs.push_back(std::move(pack));
    }
    return ReleaseCatalogError::none;
}

std::optional<ReleasePack> find_release_pack(
    const ReleaseCatalog& catalog,
    const std::string& locale) {
    std::optional<ReleasePack> result;
    for (const ReleasePack& pack : catalog.packs) {
        if (pack.locale != locale) {
            continue;
        }
        if (result.has_value() &&
            (result->bundle.sha256 != pack.bundle.sha256 ||
             result->bundle.bytes != pack.bundle.bytes ||
             result->subtitle_revision != pack.subtitle_revision)) {
            return std::nullopt;
        }
        if (!result.has_value()) {
            result = pack;
        } else {
            result->expected_by_resource.insert(pack.expected_by_resource.begin(),
                                                pack.expected_by_resource.end());
        }
    }
    return result;
}

}  // namespace leonidaradio::resources
