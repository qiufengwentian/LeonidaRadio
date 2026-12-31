#pragma once

#include "leonidaradio/radio/radio_auto_probe.hpp"
#include "leonidaradio/resources/subtitle_pack.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>

namespace leonidaradio::radio {

inline constexpr char kAutoProbeCatalogResourceId[] = "music";
inline constexpr char kAutoProbeCatalogAudioRevision[] =
    "9b01fa1d9e953562a1a4ae23781e4aef63c2fef4512b3164ccfd41fd130b7821";

struct AutoProbeCaptionPreviewState {
    std::uint64_t revision = 0;
    bool active = false;
    bool show_caption = false;
    std::uint32_t station_hash = 0;
    std::uint32_t track_hash = 0;
    float play_time = 0.0f;
    float duration = 0.0f;
    bool candidate_time_valid = false;
    double candidate_elapsed_seconds = 0.0;
    std::string title;
    std::string translated_text;
    std::string source_text;
    std::string status;
};

struct AutoProbeCaptionPreviewCatalogTrack {
    std::string audio_id;
    std::string title;
    double duration_ms = 0.0;
};

// The official music manifest is parsed once and kept as an in-memory index.
// The diagnostic ASI must not re-read the catalog while the radio plays.
using AutoProbeCaptionPreviewCatalogIndex =
    std::unordered_map<std::string, AutoProbeCaptionPreviewCatalogTrack>;

struct AutoProbeCaptionPreviewResources {
    std::filesystem::path base_directory;
    std::filesystem::path pack_path;
    std::filesystem::path catalog_resource_directory;
    std::filesystem::path font_path;
};

struct AutoProbeCaptionPreviewResolved {
    AutoProbeCaptionPreviewState state;
    std::wstring translated_text;
    std::wstring source_text;
};

[[nodiscard]] AutoProbeCaptionPreviewResources
default_auto_probe_caption_preview_resources(const std::filesystem::path& asi_path);

[[nodiscard]] AutoProbeCaptionPreviewResources
resolve_auto_probe_caption_preview_resources(const std::filesystem::path& asi_path);

[[nodiscard]] std::filesystem::path current_auto_probe_module_path();

[[nodiscard]] std::string audio_id_from_hash(std::uint32_t track_hash);

[[nodiscard]] bool load_auto_probe_caption_preview_catalog(
    const std::filesystem::path& resource_json_path,
    AutoProbeCaptionPreviewCatalogIndex& index);

[[nodiscard]] std::optional<AutoProbeCaptionPreviewCatalogTrack>
find_auto_probe_caption_preview_track(const AutoProbeCaptionPreviewCatalogIndex& index,
                                      const std::string& audio_id);

[[nodiscard]] std::optional<AutoProbeCaptionPreviewCatalogTrack>
find_auto_probe_caption_preview_track(const std::filesystem::path& resource_json_path,
                                      const std::string& audio_id);

[[nodiscard]] AutoProbeCaptionPreviewResolved resolve_auto_probe_caption_preview(
    const AutoProbeCaptionPreviewState& state,
    const AutoProbeCaptionPreviewResources& resources,
    std::optional<leonidaradio::resources::SubtitlePack>& pack);

// Same contract as above, but the caller owns the parsed catalog index so the
// production path reads the official manifest once instead of once per frame.
[[nodiscard]] AutoProbeCaptionPreviewResolved resolve_auto_probe_caption_preview(
    const AutoProbeCaptionPreviewState& state,
    const AutoProbeCaptionPreviewResources& resources,
    std::optional<leonidaradio::resources::SubtitlePack>& pack,
    const AutoProbeCaptionPreviewCatalogIndex& catalog);

class AutoProbeCaptionPreview {
public:
    explicit AutoProbeCaptionPreview(AutoProbeCaptionPreviewResources resources = {});
    ~AutoProbeCaptionPreview();
    AutoProbeCaptionPreview(const AutoProbeCaptionPreview&) = delete;
    AutoProbeCaptionPreview& operator=(const AutoProbeCaptionPreview&) = delete;

    void set_state(const AutoProbeCaptionPreviewState& state);
    void clear_for_shutdown();
    [[nodiscard]] AutoProbeCaptionPreviewState state() const;
    [[nodiscard]] bool stop_requested() const;
    void request_stop();
    // Empty while the diagnostic overlay is running. Otherwise it holds the
    // ASCII reason code why the overlay is not showing a candidate caption.
    [[nodiscard]] std::string hud_status() const;

private:
    struct Impl;
    Impl* impl_;
};

}  // namespace leonidaradio::radio
