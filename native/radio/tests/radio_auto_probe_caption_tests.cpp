// Real-resource regression for the radio candidate caption preview.
//
// This target is deliberately separate from leonidaradio_radio_auto_probe_tests:
// the fake-host probe regression must stay runnable on a fresh clone that has
// no authorized upstream release package. When the official v1.4.2 catalog and
// language pack are missing, this target reports CTest skip code 77 instead of
// failing the whole unit regression.

#include "radio_auto_probe_caption_preview.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>

#include "leonidaradio/resources/subtitle_pack.hpp"

using namespace leonidaradio::radio;

namespace {

int failures = 0;
int checks = 0;

void expect(bool condition, const char* message) {
    ++checks;
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

std::filesystem::path resolve_repository_root() {
    const char* env_root = std::getenv("LEONIDARADIO_REPO_ROOT_DIR");
    if (env_root != nullptr && *env_root != '\0') {
        return std::filesystem::path(env_root);
    }
    return {};
}

struct RealInputs {
    std::filesystem::path root;
    std::filesystem::path official_catalog;
    std::filesystem::path official_pack;
    std::filesystem::path font;
};

bool resolve_real_inputs(RealInputs& inputs) {
    inputs.root = resolve_repository_root();
    if (inputs.root.empty()) {
        return false;
    }
    inputs.official_catalog = inputs.root / ".tmp" / "upstream-v1.4.2-check" /
                              "official-catalog" / "music.resource.json";
    inputs.official_pack = inputs.root / ".tmp" / "upstream-v1.4.2-bundle-check" /
                           "allowed" / "zh-Hans" / "music.sqlite";
#ifdef LEONIDARADIO_SOURCE_DIR
    inputs.font = std::filesystem::path(LEONIDARADIO_SOURCE_DIR) / "demos" / "hud" /
                  "Maple.ttf";
#else
    inputs.font = inputs.root / "demos" / "hud" / "Maple.ttf";
#endif
    std::error_code error;
    return std::filesystem::is_regular_file(inputs.official_catalog, error) &&
           std::filesystem::is_regular_file(inputs.official_pack, error) &&
           std::filesystem::is_regular_file(inputs.font, error);
}

void test_caption_preview_uses_real_catalog_and_readonly_pack(const RealInputs& inputs) {
    const auto track = find_auto_probe_caption_preview_track(
        inputs.official_catalog, audio_id_from_hash(0x697187F7u));
    expect(track.has_value() && track->title == "Love On Your Side — THE THOMPSON TWINS" &&
               track->duration_ms == 191534.0,
           "the 8-digit lower-32-bit hash resolves through the official music.resource.json schema");
    expect(!find_auto_probe_caption_preview_track(inputs.official_catalog, "not_a_real_audio_id")
                .has_value(),
           "an unmatched hash has no fabricated catalog track");

    const leonidaradio::resources::ExpectedIdentity expected{
        kAutoProbeCatalogResourceId, kAutoProbeCatalogAudioRevision};
    std::optional<leonidaradio::resources::SubtitlePack> pack;
    expect(leonidaradio::resources::SubtitlePack::open(inputs.official_pack, expected, pack) ==
               leonidaradio::resources::ResourceError::none && pack.has_value(),
           "the authorized v1.4.2 zh-Hans music.sqlite opens read-only with the official identity");
    if (pack.has_value()) {
        expect(pack->has_native_identity(),
               "the authorized v1.4.2 music.sqlite carries its own native cue identity");
        leonidaradio::resources::QueryResult result;
        expect(pack->query_at_time(audio_id_from_hash(0x697187F7u), 130.0, result) ==
                   leonidaradio::resources::ResourceError::none &&
                   result.cue.has_value() && !result.cue->source_text.empty() &&
                   !result.cue->translated_text.empty(),
               "the real 0x697187F7 window returns non-empty source and zh-Hans translation");
        leonidaradio::resources::QueryResult placeholder;
        expect(pack->query_at_time(audio_id_from_hash(0x2225BF69u), 100.0, placeholder) ==
                   leonidaradio::resources::ResourceError::none &&
                   placeholder.cue.has_value() && placeholder.cue->source_text.empty(),
               "the 0x2225BF69 placeholder cue remains empty and is never displayed");
    }
}

void test_caption_preview_resolve_clears_on_resource_errors_and_empty_cue(
    const RealInputs& inputs) {
    const std::filesystem::path official_pack = inputs.official_pack;
    const std::filesystem::path official_font = inputs.font;
    const std::filesystem::path work =
        inputs.root / ".tmp" / "radio-probe-caption-preview" / "resolver-cases";
    std::error_code error;
    std::filesystem::create_directories(work, error);
    expect(!error, "create the .tmp resolver fixture directory");

    const auto make_state = [](std::uint32_t track_hash, double elapsed) {
        AutoProbeCaptionPreviewState state;
        state.revision = 1;
        state.active = true;
        state.show_caption = true;
        state.track_hash = track_hash;
        state.duration = 191.534f;
        state.play_time = static_cast<float>(191.534 - elapsed);
        state.candidate_time_valid = true;
        state.candidate_elapsed_seconds = elapsed;
        state.status = "诊断候选";
        return state;
    };
    const auto make_resources = [&](const std::filesystem::path& pack,
                                    const std::filesystem::path& catalog) {
        AutoProbeCaptionPreviewResources resources;
        resources.base_directory = work;
        resources.pack_path = pack;
        resources.catalog_resource_directory = catalog;
        resources.font_path = official_font;
        return resources;
    };
    const auto official_catalog_dir = inputs.official_catalog.parent_path();
    const auto staged_catalog_dir = work / "official-catalog";
    const auto probe_status = [&](std::uint32_t track_hash,
                                  double elapsed,
                                  const AutoProbeCaptionPreviewResources& resources) {
        std::optional<leonidaradio::resources::SubtitlePack> pack;
        return resolve_auto_probe_caption_preview(
            make_state(track_hash, elapsed), resources, pack);
    };
    {
        std::error_code copy_error;
        std::filesystem::create_directories(staged_catalog_dir, copy_error);
        std::filesystem::copy_file(
            official_catalog_dir / "music.resource.json",
            staged_catalog_dir / "resource.json",
            std::filesystem::copy_options::overwrite_existing, copy_error);
        expect(!copy_error,
               "stage the official eight-column music manifest into the .tmp resolver fixture");
        const auto staged = probe_status(
            0x697187F7u, 130.0,
            make_resources(official_pack, staged_catalog_dir));
        expect(staged.state.show_caption && !staged.translated_text.empty() &&
                   !staged.source_text.empty() &&
                   staged.state.title == "Love On Your Side — THE THOMPSON TWINS",
               "the staged official resource.json and authorized music.sqlite resolve a non-empty candidate cue");
    }

    {
        std::optional<leonidaradio::resources::SubtitlePack> pack;
        const auto result = resolve_auto_probe_caption_preview(
            make_state(0x697187F7u, 130.0),
            make_resources(work / "missing.sqlite", staged_catalog_dir), pack);
        expect(!result.state.show_caption &&
                   result.state.status.find("缺包") != std::string::npos &&
                   result.translated_text.empty() && result.source_text.empty(),
               "missing music.sqlite clears the caption with a readable reason");
    }
    {
        std::optional<leonidaradio::resources::SubtitlePack> pack;
        const auto result = resolve_auto_probe_caption_preview(
            make_state(0x697187F7u, 130.0),
            make_resources(official_pack, work / "missing-catalog"), pack);
        expect(!result.state.show_caption &&
                   result.state.status.find("缺 catalog resource.json") != std::string::npos,
               "missing official catalog resource.json clears the caption");
    }
    {
        std::optional<leonidaradio::resources::SubtitlePack> pack;
        const auto corrupt = work / "corrupt.sqlite";
        std::ofstream(corrupt, std::ios::binary) << "not a sqlite pack";
        const auto result = probe_status(
            0x697187F7u, 130.0,
            make_resources(corrupt, staged_catalog_dir));
        expect(!result.state.show_caption &&
                   result.state.status.find("包错误") != std::string::npos,
               "a corrupt pack clears the caption with a pack error reason");
    }
    {
        std::optional<leonidaradio::resources::SubtitlePack> pack;
        const auto result = probe_status(
            0x464A8D49u, 130.0,
            make_resources(official_pack, staged_catalog_dir));
        expect(!result.state.show_caption &&
                   result.state.status.find("无精确 audio_id 映射") != std::string::npos &&
                   result.state.title.empty(),
               "an unmatched lower-32-bit hash has no fabricated title or caption");
    }
    {
        const auto result = probe_status(
            0x2225BF69u, 100.0,
            make_resources(official_pack, staged_catalog_dir));
        expect(!result.state.show_caption &&
                   result.state.status.find("无非空 cue") != std::string::npos &&
                   result.translated_text.empty() && result.source_text.empty(),
               "the 0x2225BF69 empty placeholder never displays a fake sentence");
    }
    {
        const auto result = probe_status(
            0x697187F7u, 130.0,
            make_resources(official_pack, staged_catalog_dir));
        expect(result.state.show_caption && !result.translated_text.empty() &&
                   !result.source_text.empty() &&
                   result.state.title == "Love On Your Side — THE THOMPSON TWINS",
               "the real authorized pack and official catalog resolve a non-empty candidate cue");
    }
    {
        std::optional<leonidaradio::resources::SubtitlePack> pack;
        AutoProbeCaptionPreviewState inactive = make_state(0x697187F7u, 130.0);
        inactive.show_caption = false;
        inactive.status = "诊断候选 · 电台关闭 (ret=0)";
        const auto result = resolve_auto_probe_caption_preview(
            inactive,
            make_resources(official_pack, staged_catalog_dir), pack);
        expect(!result.state.show_caption && result.translated_text.empty() &&
                   result.source_text.empty(),
               "cleared candidate state never keeps caption text");
    }
}

}  // namespace

int main() {
    RealInputs inputs;
    if (!resolve_real_inputs(inputs)) {
        std::puts("Radio auto probe caption preview real-resource tests skipped: "
                  "authorized v1.4.2 catalog or language pack is missing.");
        return 77;
    }
    test_caption_preview_uses_real_catalog_and_readonly_pack(inputs);
    test_caption_preview_resolve_clears_on_resource_errors_and_empty_cue(inputs);
    if (failures != 0) {
        std::fprintf(stderr, "%d radio auto probe caption preview checks failed\n", failures);
        return 1;
    }
    std::printf("Radio auto probe caption preview real-resource checks executed: %d\n", checks);
    return 0;
}
