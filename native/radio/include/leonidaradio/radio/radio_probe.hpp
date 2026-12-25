#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace leonidaradio::radio {

// These are the only game-image facts independently checked for this probe.
// They identify one PE layout. They do not establish what any candidate
// object field means, whether playback is audible, or which recording plays.
inline constexpr std::uint32_t kConfirmedPeTimestamp = 1794606036u;
inline constexpr std::uint32_t kConfirmedImageSize = 184995840u;
inline constexpr std::uint64_t kMinimumReadableImageSize = 120181760u;
inline constexpr unsigned char kConfirmedImageSha256[] = {
    0xe9, 0x50, 0x20, 0xb2, 0xfa, 0x4a, 0x72, 0x1d,
    0xb3, 0xdf, 0x59, 0xfd, 0xec, 0xf7, 0x56, 0x21,
    0x73, 0x0a, 0xc5, 0x59, 0xd8, 0x83, 0x52, 0x52,
    0xf6, 0xc3, 0xb6, 0x58, 0xd5, 0xa0, 0x89, 0x93,
};

// Candidate RVAs and byte samples are unvalidated third-party leads. They are
// checked only through PE section mapping and never grant permission to read
// a game data slot or structure offset.
struct CandidateFunction {
    std::string_view name;
    std::uint32_t rva;
    std::size_t signature_length;
};

inline constexpr unsigned char kPlayerRadioEntitySignature[] = {
    0x74, 0x15, 0x48, 0x8b, 0x80, 0xa8, 0x01, 0x00, 0x00};
inline constexpr unsigned char kCurrentStationSignature[] = {
    0xbe, 0x02, 0x00, 0x00, 0x00, 0x48, 0x85, 0xc0, 0x75, 0x70};
inline constexpr unsigned char kClockFunctionSignature[] = {
    0x00, 0xc5, 0x78, 0x28, 0x9d, 0xd0, 0x03, 0x00};

inline constexpr std::uint32_t kPlayerRadioEntityRva = 0x4FD4560u;
inline constexpr std::uint32_t kCurrentStationRva = 0x127200u;
inline constexpr std::uint32_t kClockFunctionRva = 0x51D3B90u;
inline constexpr std::uint64_t kMaximumImageBytes = 0xFFFFFFFFu;

inline constexpr std::span<const unsigned char> playerRadioEntityBytes() noexcept {
    return kPlayerRadioEntitySignature;
}
inline constexpr std::span<const unsigned char> currentStationBytes() noexcept {
    return kCurrentStationSignature;
}
inline constexpr std::span<const unsigned char> clockFunctionBytes() noexcept {
    return kClockFunctionSignature;
}

inline constexpr CandidateFunction kCandidateFunctions[] = {
    {"GetPlayerRadioEntity", kPlayerRadioEntityRva, sizeof(kPlayerRadioEntitySignature)},
    {"GetCurrentRadioStation", kCurrentStationRva, sizeof(kCurrentStationSignature)},
    {"candidate_clock_function", kClockFunctionRva, sizeof(kClockFunctionSignature)},
};

enum class ProbeGate {
    ready,
    version_gate,
    image_size_gate,
    range_gate,
    signature_gate,
};

struct GateResult {
    ProbeGate gate = ProbeGate::ready;
    std::string_view missing;
    CandidateFunction failed_candidate{};
};

struct MappedSection {
    std::uint32_t virtual_address = 0;
    std::uint32_t virtual_size = 0;
    std::uint32_t raw_offset = 0;
    std::uint32_t raw_size = 0;
};


struct PeHeaders {
    bool valid = false;
    std::uint32_t pe_offset = 0;
    std::uint16_t section_count = 0;
    std::uint16_t optional_size = 0;
    std::uint32_t timestamp = 0;
    std::uint32_t image_size = 0;
    std::uint32_t header_size = 0;
};

// Validates every fixed PE header range before copying any field. Truncated,
// malformed, or non-x64 optional headers return invalid without a partial read.
PeHeaders validate_pe_headers(std::span<const unsigned char> file) noexcept;

// Converts an RVA only through an explicit section table. No implicit
// "RVA equals file offset" rule is permitted.
bool rva_to_file_offset(std::span<const MappedSection> sections,
                        std::uint64_t file_size,
                        std::uint32_t rva,
                        std::size_t length,
                        std::uint64_t& file_offset) noexcept;

// Checks copied image metadata and non-executed bytes. The caller supplies
// already mapped bytes only for the requested small range.
GateResult check_image_gate(std::uint32_t pe_timestamp,
                            std::uint32_t image_size,
                            std::uint64_t mapped_bytes,
                            std::uint32_t candidate_rva,
                            std::span<const unsigned char> bytes);

}  // namespace leonidaradio::radio
