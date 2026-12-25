#include "leonidaradio/radio/radio_probe.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace leonidaradio::radio {

bool rva_to_file_offset(std::span<const MappedSection> sections,
                        std::uint64_t file_size,
                        std::uint32_t rva,
                        std::size_t length,
                        std::uint64_t& file_offset) noexcept {
    const std::uint64_t end = static_cast<std::uint64_t>(rva) + length;
    for (const MappedSection& section : sections) {
        const std::uint64_t relative = static_cast<std::uint64_t>(rva) - section.virtual_address;
        const std::uint32_t virtual_span =
            section.virtual_size != 0 ? section.virtual_size : section.raw_size;
        if (rva < section.virtual_address || end > static_cast<std::uint64_t>(section.virtual_address) + virtual_span ||
            relative + length > section.raw_size) {
            continue;
        }
        const std::uint64_t offset = static_cast<std::uint64_t>(section.raw_offset) + relative;
        if (offset > file_size || length > file_size - offset) {
            return false;
        }
        file_offset = offset;
        return true;
    }
    return false;
}

GateResult check_image_gate(std::uint32_t pe_timestamp,
                            std::uint32_t image_size,
                            std::uint64_t mapped_bytes,
                            std::uint32_t candidate_rva,
                            std::span<const unsigned char> bytes) {
    if (pe_timestamp != kConfirmedPeTimestamp || image_size != kConfirmedImageSize) {
        return {ProbeGate::version_gate, "confirmed_game_build", {}};
    }
    const CandidateFunction* known = nullptr;
    for (const CandidateFunction& candidate : kCandidateFunctions) {
        if (candidate.rva == candidate_rva) {
            known = &candidate;
            break;
        }
    }
    if (known == nullptr) {
        return {ProbeGate::range_gate, "known_candidate_rva", {}};
    }
    if (mapped_bytes < kMinimumReadableImageSize ||
        static_cast<std::uint64_t>(candidate_rva) + bytes.size() > mapped_bytes) {
        return {ProbeGate::range_gate, "in_range_candidate", *known};
    }
    if (bytes.empty()) {
        return {ProbeGate::range_gate, "in_range_candidate", *known};
    }
    const auto expected = candidate_rva == kPlayerRadioEntityRva
        ? playerRadioEntityBytes()
        : (candidate_rva == kCurrentStationRva ? currentStationBytes() : clockFunctionBytes());
    if (bytes.size() != expected.size() ||
        std::memcmp(bytes.data(), expected.data(), expected.size()) != 0) {
        return {ProbeGate::signature_gate, "candidate_function_signature", *known};
    }
    return {};
}

}  // namespace leonidaradio::radio
