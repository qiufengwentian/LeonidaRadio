#include "leonidaradio/radio/radio_probe.hpp"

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
}  // namespace

int main() {
    test_gate_rejects_wrong_build_and_size();
    test_gate_limits_range_and_known_candidates();
    test_candidate_byte_signatures_are_required();
    test_rva_mapping_uses_explicit_section_table();
    if (failures != 0) {
        std::cerr << failures << " probe assertion(s) failed\n";
        return 1;
    }
    std::cout << "radio probe gate tests passed\n";
    return 0;
}
