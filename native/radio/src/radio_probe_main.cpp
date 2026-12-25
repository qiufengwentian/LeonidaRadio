#include "leonidaradio/radio/radio_probe.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace leonidaradio::radio;

struct MappedFile {
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE mapping = nullptr;
    const unsigned char* bytes = nullptr;
    std::uint64_t size = 0;

    ~MappedFile() {
        if (bytes != nullptr) {
            UnmapViewOfFile(bytes);
        }
        if (mapping != nullptr) {
            CloseHandle(mapping);
        }
        if (file != INVALID_HANDLE_VALUE) {
            CloseHandle(file);
        }
    }

    bool open_read_only(const wchar_t* path) {
        file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            return false;
        }
        LARGE_INTEGER length{};
        if (!GetFileSizeEx(file, &length) || length.QuadPart <= 0 ||
            static_cast<std::uint64_t>(length.QuadPart) > 0xFFFFFFFFu) {
            return false;
        }
        size = static_cast<std::uint64_t>(length.QuadPart);
        mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (mapping == nullptr) {
            return false;
        }
        bytes = static_cast<const unsigned char*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
        return bytes != nullptr;
    }
};

bool sha256_file(HANDLE file, std::array<unsigned char, 32>& digest) noexcept {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = false;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        return false;
    }
    DWORD object_size = 0;
    DWORD result_size = 0;
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH,
                          reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size),
                          &result_size, 0) >= 0) {
        std::vector<unsigned char> object(object_size);
        if (BCryptCreateHash(algorithm, &hash, object.data(), object_size, nullptr, 0, 0) >= 0) {
            std::array<unsigned char, 1u << 16> buffer{};
            DWORD read = 0;
            ok = true;
            for (;;) {
                read = 0;
                if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
                    ok = false;
                    break;
                }
                if (read == 0) {
                    break;
                }
                if (BCryptHashData(hash, buffer.data(), read, 0) < 0) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                ok = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0;
            }
            BCryptDestroyHash(hash);
        }
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok;
}

std::vector<MappedSection> read_sections(const MappedFile& image, std::uint32_t pe_offset,
                                         std::uint16_t section_count,
                                         std::uint16_t optional_size) {
    std::vector<MappedSection> sections;
    const std::uint64_t table = static_cast<std::uint64_t>(pe_offset) + 24u + optional_size;
    if (table > image.size || static_cast<std::uint64_t>(section_count) * sizeof(IMAGE_SECTION_HEADER) >
                                  image.size - table) {
        return sections;
    }
    for (std::uint16_t index = 0; index < section_count; ++index) {
        IMAGE_SECTION_HEADER section{};
        std::memcpy(&section, image.bytes + table + index * sizeof(section), sizeof(section));
        sections.push_back(MappedSection{section.VirtualAddress, section.Misc.VirtualSize,
                                         section.PointerToRawData, section.SizeOfRawData});
    }
    return sections;
}

}  // namespace

// Standalone, read-only file-image observation. This verifies only PE identity
// and the presence of bounded, non-executed signature bytes. Runtime objects
// are deliberately not read because no candidate slot has a verified mapping.
int wmain(int argc, wchar_t** argv) {
    if (argc != 3 || std::wstring_view(argv[1]) != L"--image") {
        std::printf("event=radio_probe state=unavailable reason=invalid_arguments\n");
        return 2;
    }
    MappedFile image;
    if (!image.open_read_only(argv[2])) {
        std::printf("event=radio_probe state=unavailable reason=image_read_failed\n");
        return 1;
    }
    if (image.size < 64 || image.bytes[0] != 'M' || image.bytes[1] != 'Z') {
        std::printf("event=radio_probe state=unavailable reason=pe_header_invalid gate=version_gate\n");
        return 1;
    }
    std::uint32_t pe_offset = 0;
    std::memcpy(&pe_offset, image.bytes + 0x3C, sizeof(pe_offset));
    if (pe_offset > image.size - 24 || image.bytes[pe_offset] != 'P' ||
        image.bytes[pe_offset + 1] != 'E' || image.bytes[pe_offset + 2] != 0 ||
        image.bytes[pe_offset + 3] != 0) {
        std::printf("event=radio_probe state=unavailable reason=pe_header_invalid gate=version_gate\n");
        return 1;
    }
    IMAGE_FILE_HEADER file_header{};
    std::memcpy(&file_header, image.bytes + pe_offset + 4, sizeof(file_header));
    IMAGE_OPTIONAL_HEADER64 optional{};
    if (file_header.SizeOfOptionalHeader < sizeof(optional)) {
        std::printf("event=radio_probe state=unavailable reason=pe_format_unsupported gate=version_gate\n");
        return 1;
    }
    std::memcpy(&optional, image.bytes + pe_offset + 24, sizeof(optional));
    const std::uint32_t image_size = optional.SizeOfImage;
    const std::uint32_t timestamp = file_header.TimeDateStamp;
    if (static_cast<std::uint64_t>(optional.SizeOfHeaders) > image.size) {
        std::printf("event=radio_probe state=unavailable reason=pe_header_invalid gate=version_gate\n");
        return 1;
    }

    if (timestamp != kConfirmedPeTimestamp || image_size != kConfirmedImageSize) {
        std::printf("event=radio_probe state=unavailable reason=build_mismatch gate=version_gate "
                    "timestamp=%u image_size=%u runtime_read=none missing=confirmed_game_build\n",
                    timestamp, image_size);
        return 0;
    }
    std::array<unsigned char, 32> digest{};
    if (!sha256_file(image.file, digest) ||
        std::memcmp(digest.data(), kConfirmedImageSha256, digest.size()) != 0) {
        std::printf("event=radio_probe state=unavailable reason=build_mismatch gate=image_hash_gate "
                    "timestamp=%u image_size=%u runtime_read=none missing=confirmed_game_build\n",
                    timestamp, image_size);
        return 0;
    }
    const std::uint16_t section_count = file_header.NumberOfSections;
    const std::uint16_t optional_size = file_header.SizeOfOptionalHeader;
    const std::vector<MappedSection> sections =
        read_sections(image, pe_offset, section_count, optional_size);
    std::string candidates;
    for (const CandidateFunction& candidate : kCandidateFunctions) {
        std::uint64_t file_offset = 0;
        if (!rva_to_file_offset(sections, image.size, candidate.rva,
                                candidate.signature_length, file_offset)) {
            std::printf("event=radio_probe state=unavailable reason=range_invalid gate=range_gate "
                        "timestamp=%u image_size=%u failed_candidate=%.*s runtime_read=none\n",
                        timestamp, image_size, static_cast<int>(candidate.name.size()),
                        candidate.name.data());
            return 0;
        }
        const std::span<const unsigned char> bytes(
            image.bytes + static_cast<std::size_t>(file_offset), candidate.signature_length);
        const GateResult gate = check_image_gate(
            timestamp, image_size, image.size, candidate.rva, bytes);
        if (gate.gate != ProbeGate::ready) {
            std::printf("event=radio_probe state=unavailable reason=signature_mismatch "
                        "gate=signature_gate timestamp=%u image_size=%u failed_candidate=%.*s "
                        "runtime_read=none missing=verified_candidate_signatures\n",
                        timestamp, image_size, static_cast<int>(candidate.name.size()),
                        candidate.name.data());
            return 0;
        }
        if (!candidates.empty()) {
            candidates += ',';
        }
        candidates += candidate.name;
    }
    // The PE build hash and three bounded candidate byte ranges passed. This
    // branch must only ever describe static candidate bytes. It cannot admit
    // playback identity, audible evidence, progress, or a subtitle audio_id.
    std::printf(
        "event=radio_probe state=unavailable reason=object_gates_unverified "
        "build_gate=confirmed_image_sha256 timestamp=%u image_size=%u "
        "static_candidates=%s runtime_read=none "
        "missing=verified_data_slot,"
        "verified_structure_semantics,"
        "verified_audible_gate,verified_recording_identity,verified_progress_clock,"
        "verified_recording_to_audio_id_mapping\n",
        timestamp, image_size, candidates.c_str());
    return 0;
}
