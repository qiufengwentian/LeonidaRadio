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


PeHeaders validate_pe_headers(std::span<const unsigned char> file) noexcept {
    PeHeaders result;
    if (file.size() < 0x40 || file[0] != 'M' || file[1] != 'Z') {
        return result;
    }
    std::uint32_t pe_offset = 0;
    std::memcpy(&pe_offset, file.data() + 0x3c, sizeof(pe_offset));
    constexpr std::uint64_t kDosHeaderAfterPESignature = 24u;
    if (static_cast<std::uint64_t>(pe_offset) > file.size() ||
        file.size() - pe_offset < kDosHeaderAfterPESignature ||
        file[pe_offset] != 'P' || file[pe_offset + 1] != 'E' ||
        file[pe_offset + 2] != 0 || file[pe_offset + 3] != 0) {
        return result;
    }
    IMAGE_FILE_HEADER file_header{};
    constexpr std::uint64_t kFileHeaderOffset = 4u;
    const std::uint64_t file_header_start =
        static_cast<std::uint64_t>(pe_offset) + kFileHeaderOffset;
    if (file_header_start > file.size() ||
        file.size() - file_header_start < sizeof(file_header)) {
        return result;
    }
    std::memcpy(&file_header, file.data() + pe_offset + kFileHeaderOffset, sizeof(file_header));
    if (file_header.SizeOfOptionalHeader < sizeof(IMAGE_OPTIONAL_HEADER64)) {
        return result;
    }
    constexpr std::uint64_t kOptionalHeaderOffset = 24u;
    const std::uint64_t optional_start = static_cast<std::uint64_t>(pe_offset) + kOptionalHeaderOffset;
    const std::uint64_t optional_end = optional_start + file_header.SizeOfOptionalHeader;
    if (optional_start > file.size() || optional_end > file.size() ||
        file_header.SizeOfOptionalHeader < sizeof(IMAGE_OPTIONAL_HEADER64) ||
        file.size() - optional_start < sizeof(IMAGE_OPTIONAL_HEADER64)) {
        return result;
    }
    IMAGE_OPTIONAL_HEADER64 optional{};
    std::memcpy(&optional, file.data() + optional_start, sizeof(optional));
    if (optional.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        static_cast<std::uint64_t>(optional.SizeOfHeaders) > file.size() ||
        optional.SizeOfHeaders < optional_end) {
        return result;
    }
    const std::uint64_t section_table =
        static_cast<std::uint64_t>(pe_offset) + kOptionalHeaderOffset + file_header.SizeOfOptionalHeader;
    if (section_table > file.size() ||
        static_cast<std::uint64_t>(file_header.NumberOfSections) * sizeof(IMAGE_SECTION_HEADER) >
            file.size() - section_table) {
        return result;
    }
    result.valid = true;
    result.pe_offset = pe_offset;
    result.section_count = file_header.NumberOfSections;
    result.optional_size = file_header.SizeOfOptionalHeader;
    result.timestamp = file_header.TimeDateStamp;
    result.image_size = optional.SizeOfImage;
    result.header_size = optional.SizeOfHeaders;
    return result;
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
