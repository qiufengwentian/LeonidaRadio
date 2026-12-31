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

using AutoProbeCaptionPreviewState = AutoProbeDisplayState;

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

// Invoked inside the Impl destructor body, before its members are destroyed: on the cleanup
// thread when one started, else on the constructing thread when it could not start; the context must remain valid for that later callback.
using AutoProbeCaptionPreviewCleanupObserver = void (*)(void* context);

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
    explicit AutoProbeCaptionPreview(
        AutoProbeCaptionPreviewResources resources = {},
        AutoProbeCaptionPreviewCleanupObserver cleanup_observer = nullptr,
        void* cleanup_context = nullptr);
    ~AutoProbeCaptionPreview();
    AutoProbeCaptionPreview(const AutoProbeCaptionPreview&) = delete;
    AutoProbeCaptionPreview& operator=(const AutoProbeCaptionPreview&) = delete;

    void set_state(const AutoProbeCaptionPreviewState& state);
    void clear_for_shutdown();
    [[nodiscard]] AutoProbeCaptionPreviewState state() const;
    [[nodiscard]] bool stop_requested() const;
    // Non-blocking: publishes the stop signal and wakes the pinned cleanup
    // thread. Impl stays alive until ordinary destruction or reload handoff,
    // and the cleanup thread remains its sole deleter.
    void request_stop();
    // Non-blocking reload handoff for a script fiber that will be deleted
    // without running this wrapper's destructor. After calling it, the
    // wrapper must not be used again. The callback only signals shutdown and
    // ownership handoff; the background cleanup thread destroys Impl even if
    // shutdown completed before this late handoff.
    void request_unload_cleanup();
    // Empty while the diagnostic overlay is running. Otherwise it holds the
    // ASCII reason code why the overlay is not showing a candidate caption.
    [[nodiscard]] std::string hud_status() const;

private:
    struct Impl;
    Impl* impl_;
    bool cleanup_unavailable_ = false;
};

}  // namespace leonidaradio::radio
