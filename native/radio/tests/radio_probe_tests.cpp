#include "leonidaradio/radio/radio_probe.hpp"

#include <cstring>
#include <iostream>
#include <string_view>
#include <vector>

using namespace leonidaradio::radio;

namespace {
int failures = 0;

void expect(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}


std::vector<unsigned char> truncated_pe(std::size_t size, std::uint32_t optional_size) {
    std::vector<unsigned char> image(size, 0);
    if (size >= 2) {
        image[0] = 'M';
        image[1] = 'Z';
    }
    if (size >= 0x40) {
        const std::uint32_t pe = 0x40;
        std::memcpy(image.data() + 0x3c, &pe, sizeof(pe));
        if (size >= pe + 4) {
            image[pe] = 'P';
            image[pe + 1] = 'E';
        }
        if (size >= pe + 4 + 18) {
            std::memcpy(image.data() + pe + 4 + 16, &optional_size, sizeof(optional_size));
        }
    }
    return image;
}

std::vector<unsigned char> bytes_of(std::span<const unsigned char> source) {
    return std::vector<unsigned char>(source.begin(), source.end());
}

void test_gate_rejects_wrong_build_and_size() {
    const auto bytes = bytes_of(playerRadioEntityBytes());
    GateResult gate = check_image_gate(1u, kConfirmedImageSize, kMinimumReadableImageSize, kPlayerRadioEntityRva, bytes);
    expect(gate.gate == ProbeGate::version_gate && gate.missing == "confirmed_game_build",
           "a PE timestamp mismatch never opens candidate reads");
    gate = check_image_gate(kConfirmedPeTimestamp, kConfirmedImageSize + 1u, kMinimumReadableImageSize, kPlayerRadioEntityRva, bytes);
    expect(gate.gate == ProbeGate::version_gate, "an image size mismatch never opens candidate reads");
    gate = check_image_gate(kConfirmedPeTimestamp, kConfirmedImageSize, kMinimumReadableImageSize - 1u, kPlayerRadioEntityRva, bytes);
    expect(gate.gate == ProbeGate::range_gate, "an undersized mapped range is rejected");
}

void test_gate_limits_range_and_known_candidates() {
    const auto bytes = bytes_of(playerRadioEntityBytes());
    GateResult gate = check_image_gate(kConfirmedPeTimestamp, kConfirmedImageSize, kMinimumReadableImageSize, kPlayerRadioEntityRva, {});
    expect(gate.gate == ProbeGate::range_gate, "an empty read cannot pass the range gate");
    std::vector<unsigned char> beyond_range(4, 0);
    gate = check_image_gate(kConfirmedPeTimestamp, kConfirmedImageSize, 2u,
                            kPlayerRadioEntityRva, beyond_range);
    expect(gate.gate == ProbeGate::range_gate && gate.missing == "in_range_candidate",
           "a read beyond the mapped range is rejected");
    gate = check_image_gate(kConfirmedPeTimestamp, kConfirmedImageSize, kMinimumReadableImageSize, 0xAB5CDF8u, beyond_range);
    expect(gate.gate == ProbeGate::range_gate && gate.missing == "known_candidate_rva",
           "unverified data-slot addresses remain closed");
}

void test_candidate_byte_signatures_are_required() {
    auto bytes = bytes_of(playerRadioEntityBytes());
    bytes[0] ^= 0xFF;
    GateResult gate = check_image_gate(kConfirmedPeTimestamp, kConfirmedImageSize, kMinimumReadableImageSize, kPlayerRadioEntityRva, bytes);
    expect(gate.gate == ProbeGate::signature_gate &&
               gate.failed_candidate.name == "GetPlayerRadioEntity" &&
               gate.missing == "candidate_function_signature",
           "a changed candidate byte never opens reads");
    for (const CandidateFunction& candidate : kCandidateFunctions) {
        std::span<const unsigned char> signature;
        if (candidate.rva == kPlayerRadioEntityRva) {
            signature = playerRadioEntityBytes();
        } else if (candidate.rva == kCurrentStationRva) {
            signature = currentStationBytes();
        } else {
            signature = clockFunctionBytes();
        }
        const auto signed_bytes = bytes_of(signature);
        gate = check_image_gate(kConfirmedPeTimestamp, kConfirmedImageSize, kMinimumReadableImageSize, candidate.rva, signed_bytes);
        expect(gate.gate == ProbeGate::ready, "candidate byte samples pass only on exact bounded matches");
    }
}

void test_rva_mapping_uses_explicit_section_table() {
    const MappedSection sections[] = {
        {0x1000u, 0x200u, 0x400u, 0x200u},
        {0x5000u, 0x100u, 0x1000u, 0x80u},
    };
    std::uint64_t offset = 0;
    expect(rva_to_file_offset(sections, 0x2000u, 0x1020u, 8, offset) && offset == 0x420u,
           "RVA maps through the matching section's raw pointer");
    expect(!rva_to_file_offset(sections, 0x2000u, 0x5090u, 4, offset),
           "an RVA into virtual padding has no raw file bytes");
    expect(!rva_to_file_offset(sections, 0x2000u, 0x5200u, 4, offset),
           "a virtual size larger than raw size cannot read past raw data");
    expect(!rva_to_file_offset(sections, 0x2000u, 0x9000u, 4, offset),
           "an RVA outside every section never falls back to identity mapping");
    expect(!rva_to_file_offset(sections, 0x404u, 0x1000u, 8, offset),
           "raw range is checked against the real file size");
}

void test_pe_header_parser_bounds_every_copy() {
    expect(!validate_pe_headers({}).valid,
           "an empty image is rejected before any header read");
    expect(!validate_pe_headers(truncated_pe(2, 240)).valid,
           "a two-byte MZ prefix is rejected before any header read");
    expect(!validate_pe_headers(truncated_pe(4, 240)).valid,
           "a non-PE prefix is rejected");
    expect(!validate_pe_headers(truncated_pe(0x44, 240)).valid,
           "a file shorter than a DOS header is rejected");
    expect(!validate_pe_headers(truncated_pe(0x58, 240)).valid,
           "a file ending before the complete COFF header is rejected");
    auto exact_optional = truncated_pe(0x40 + 24 + 120, 240);
    expect(!validate_pe_headers(exact_optional).valid,
           "a truncated optional header is rejected before any optional-header copy");
    auto short_optional = truncated_pe(0x40 + 24 + 120, 120);
    expect(!validate_pe_headers(short_optional).valid,
           "an optional header shorter than x64 fields is rejected");
    auto partial_optional_header = truncated_pe(0x40 + 24 + 20 + 240, 0x100);
    expect(!validate_pe_headers(partial_optional_header).valid,
           "an optional header claiming more bytes than the file holds is rejected");
    auto truncated_section_table = truncated_pe(0x40 + 24 + 240 + 20, 240);
    expect(!validate_pe_headers(truncated_section_table).valid,
           "a truncated section table is rejected before section copies");
    auto oversized_optional = truncated_pe(0x40 + 24 + 240, 0xFFFF);
    expect(!validate_pe_headers(oversized_optional).valid,
           "an optional header that extends outside the image is rejected");
    auto invalid_optional_size = truncated_pe(0x40 + 24 + 240, 239);
    expect(!validate_pe_headers(invalid_optional_size).valid,
           "a non-x64 optional header is rejected by the PE format gate");

    std::vector<unsigned char> header(0x40 + 24 + 240, 0);
    header[0] = 'M';
    header[1] = 'Z';
    const std::uint32_t pe = 0x40;
    std::memcpy(header.data() + 0x3c, &pe, sizeof(pe));
    header[pe] = 'P';
    header[pe + 1] = 'E';
    const std::uint16_t optional_size = 240;
    std::memcpy(header.data() + pe + 4 + 16, &optional_size, sizeof(optional_size));
    const std::uint16_t magic = 0x20B;
    std::memcpy(header.data() + pe + 24, &magic, sizeof(magic));
    const std::uint32_t timestamp = kConfirmedPeTimestamp;
    std::memcpy(header.data() + pe + 4 + 4, &timestamp, sizeof(timestamp));
    const std::uint32_t image_size = kConfirmedImageSize;
    std::memcpy(header.data() + pe + 24 + 56, &image_size, sizeof(image_size));
    const std::uint32_t header_size = static_cast<std::uint32_t>(header.size());
    std::memcpy(header.data() + pe + 24 + 60, &header_size, sizeof(header_size));
    std::memcpy(header.data() + pe + 24 + 120, &header_size, sizeof(header_size));
    const PeHeaders parsed = validate_pe_headers(header);
    expect(parsed.valid && parsed.pe_offset == pe &&
               parsed.timestamp == kConfirmedPeTimestamp &&
               parsed.image_size == kConfirmedImageSize &&
               parsed.optional_size == optional_size,
           "a complete in-range x64 PE header is parsed");
}

}  // namespace

int main() {
    test_gate_rejects_wrong_build_and_size();
    test_gate_limits_range_and_known_candidates();
    test_candidate_byte_signatures_are_required();
    test_rva_mapping_uses_explicit_section_table();
    test_pe_header_parser_bounds_every_copy();
    if (failures != 0) {
        std::cerr << failures << " probe assertion(s) failed\n";
        return 1;
    }
    std::cout << "radio probe gate tests passed\n";
    return 0;
}
