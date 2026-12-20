// LS-004 static-prop (sprp) Game Lump regression tests.
//
// Every fixture in this file is built from first principles against the
// documented v4/v5/v6/v10 record layouts — no production helper constructs the
// expected identifiers. In particular the sprp fourCC is written as the
// independently verified physical byte sequence 70 72 70 73 (little-endian
// integer 0x73707270, the conventional 'sprp' multi-character literal), so a
// byte-order regression in the parser is caught here.
#include "libresource/bsp/map.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using Bytes = std::vector<std::uint8_t>;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void append_u16(Bytes& bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xffU));
    bytes.push_back(static_cast<std::uint8_t>(value >> 8U));
}

void append_u32(Bytes& bytes, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        bytes.push_back(static_cast<std::uint8_t>((value >> (i * 8U)) & 0xffU));
}

void append_f32(Bytes& bytes, float value) {
    std::uint32_t bits{};
    static_assert(sizeof(bits) == sizeof(value));
    std::memcpy(&bits, &value, sizeof(bits));
    append_u32(bytes, bits);
}

void patch_u32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        bytes.at(offset + i) = static_cast<std::uint8_t>((value >> (i * 8U)) & 0xffU);
}

void write_file(const std::filesystem::path& path, const Bytes& bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    require(file.good(), "failed to write fixture");
}

constexpr std::size_t kHeaderSize = 1036;

Bytes make_header() {
    Bytes bytes(kHeaderSize, 0);
    bytes[0] = 'V'; bytes[1] = 'B'; bytes[2] = 'S'; bytes[3] = 'P';
    patch_u32(bytes, 4, 20);
    patch_u32(bytes, kHeaderSize - 4, 1);
    return bytes;
}

void append_lump(Bytes& bytes, std::size_t index, const Bytes& data) {
    while (bytes.size() % 4 != 0) bytes.push_back(0);
    const auto offset = static_cast<std::uint32_t>(bytes.size());
    bytes.insert(bytes.end(), data.begin(), data.end());
    patch_u32(bytes, 8 + index * 16, offset);
    patch_u32(bytes, 8 + index * 16 + 4, static_cast<std::uint32_t>(data.size()));
}

// One Game Lump directory entry as fed to build_bsp().
struct GameEntry {
    std::array<std::uint8_t, 4> id{};
    std::uint16_t flags = 0;
    std::uint16_t version = 0;
    Bytes payload;                 // appended at an absolute file offset
    bool synthetic_offset = false; // record forced_offset/forced_length only
    std::uint32_t forced_offset = 0;
    std::uint32_t forced_length = 0;
};

// Builds a VBSP whose lump 35 holds the given Game Lump directory. Each entry
// payload (unless synthetic) is appended after the directory and referenced by
// an absolute file offset — the same addressing real BSPs use.
Bytes build_bsp(const std::vector<GameEntry>& entries) {
    Bytes bytes = make_header();
    Bytes directory;
    append_u32(directory, static_cast<std::uint32_t>(entries.size()));
    for (const auto& entry : entries) {
        directory.insert(directory.end(), entry.id.begin(), entry.id.end());
        append_u16(directory, entry.flags);
        append_u16(directory, entry.version);
        append_u32(directory, 0); // patched below
        append_u32(directory, 0);
    }
    append_lump(bytes, 35, directory);
    const auto directory_offset = static_cast<std::size_t>(bytes[8 + 35 * 16]) |
        (static_cast<std::size_t>(bytes[9 + 35 * 16]) << 8U) |
        (static_cast<std::size_t>(bytes[10 + 35 * 16]) << 16U) |
        (static_cast<std::size_t>(bytes[11 + 35 * 16]) << 24U);
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const auto field = directory_offset + 4 + i * 16 + 8;
        if (entries[i].synthetic_offset) {
            patch_u32(bytes, field, entries[i].forced_offset);
            patch_u32(bytes, field + 4, entries[i].forced_length);
            continue;
        }
        const auto payload_offset = static_cast<std::uint32_t>(bytes.size());
        bytes.insert(bytes.end(), entries[i].payload.begin(), entries[i].payload.end());
        patch_u32(bytes, field, payload_offset);
        patch_u32(bytes, field + 4, static_cast<std::uint32_t>(entries[i].payload.size()));
    }
    return bytes;
}

struct RecordSpec {
    std::array<float, 3> origin{};
    std::array<float, 3> angles{};
    std::uint16_t model_index = 0;
    std::uint16_t first_leaf = 0;
    std::uint16_t leaf_count = 0;
    std::int32_t skin = 0;
};

// Static-prop record layouts (Valve wiki / srctools):
//   v4  56 B: origin(12) angles(12) model(2) firstLeaf(2) leafCount(2)
//              solid(1) flags(1) skin(4) fadeMin(4) fadeMax(4) lighting(12)
//   v5  60 B: v4 + fadeScale(4)
//   v6  64 B: v5 + minDXLevel(2) maxDXLevel(2)
//   v10 72 B: v6 + 8 further bytes
Bytes make_record(std::uint16_t version, const RecordSpec& spec) {
    Bytes record;
    for (float value : spec.origin) append_f32(record, value);
    for (float value : spec.angles) append_f32(record, value);
    append_u16(record, spec.model_index);
    append_u16(record, spec.first_leaf);
    append_u16(record, spec.leaf_count);
    record.push_back(1); // solid: physics prop
    record.push_back(0); // flags
    append_u32(record, static_cast<std::uint32_t>(spec.skin));
    append_f32(record, 1000.0F);
    append_f32(record, 2000.0F);
    for (int i = 0; i < 3; ++i) append_f32(record, 0.0F); // lighting origin
    require(record.size() == 56, "v4 record must be 56 bytes");
    if (version >= 5) append_f32(record, 1.0F); // fade scale
    if (version >= 6) { append_u16(record, 0); append_u16(record, 0); } // DX levels
    if (version >= 10) for (int i = 0; i < 8; ++i) record.push_back(0);
    std::size_t expected = 56;
    if (version >= 5) expected += 4;
    if (version >= 6) expected += 4;
    if (version >= 10) expected += 8;
    require(record.size() == expected, "record size does not match its version");
    return record;
}

Bytes make_sprp_payload(std::uint16_t version, const std::vector<std::string>& models,
                        const std::vector<std::uint16_t>& leaves,
                        const std::vector<RecordSpec>& records,
                        int declared_instances = -1, std::size_t trailing_bytes = 0,
                        int dictionary_declared = -1, int leaf_declared = -1) {
    Bytes payload;
    append_u32(payload, static_cast<std::uint32_t>(dictionary_declared < 0
        ? static_cast<int>(models.size()) : dictionary_declared));
    for (const auto& model : models) {
        require(model.size() < 128, "fixture model name too long");
        payload.insert(payload.end(), model.begin(), model.end());
        payload.resize(payload.size() + (128 - model.size()), 0);
    }
    append_u32(payload, static_cast<std::uint32_t>(leaf_declared < 0
        ? static_cast<int>(leaves.size()) : leaf_declared));
    for (const auto leaf : leaves) append_u16(payload, leaf);
    append_u32(payload, static_cast<std::uint32_t>(
        declared_instances < 0 ? static_cast<int>(records.size()) : declared_instances));
    for (const auto& record : records) {
        const auto bytes = make_record(version, record);
        payload.insert(payload.end(), bytes.begin(), bytes.end());
    }
    payload.resize(payload.size() + trailing_bytes, 0);
    return payload;
}

GameEntry sprp_entry(std::uint16_t version, Bytes payload, std::uint16_t flags = 0) {
    GameEntry entry;
    // Independently verified physical fourCC bytes of a real-world sprp entry:
    // 70 72 70 73. Deliberately NOT composed through a 'sprp' literal helper.
    entry.id = {0x70, 0x72, 0x70, 0x73};
    entry.flags = flags;
    entry.version = version;
    entry.payload = std::move(payload);
    return entry;
}

GameEntry other_entry(const std::array<std::uint8_t, 4>& id, std::uint16_t version,
                      Bytes payload = {}) {
    GameEntry entry;
    entry.id = id;
    entry.version = version;
    entry.payload = std::move(payload);
    return entry;
}

struct RunResult {
    std::vector<libresource::bsp::StaticPropInstance> props;
    libresource::bsp::StaticPropInspection inspection;
    bool threw = false;
    std::string error;
};

// Exercises the throwing API while capturing the structured inspection.
RunResult run_static_props(const Bytes& bsp) {
    RunResult result;
    const auto map = libresource::bsp::Map::from_bytes(bsp, "maps/fixture.bsp");
    try {
        result.props = map.static_props(std::nullopt, &result.inspection);
    } catch (const std::exception& error) {
        result.threw = true;
        result.error = error.what();
    }
    return result;
}

// Exercises the non-throwing companion inspection.
libresource::bsp::StaticPropInspection run_inspection(const Bytes& bsp) {
    const auto map = libresource::bsp::Map::from_bytes(bsp, "maps/fixture.bsp");
    return map.inspect_static_props();
}

bool contains(const std::string& haystack, const std::string& needle) {
    return haystack.find(needle) != std::string::npos;
}

void test_verified_fourcc_success() {
    // Four directory entries with their raw physical bytes: dprp = 70 72 70 64,
    // sprp = 70 72 70 73, dplt = 74 6c 70 64, dplh = 68 6c 70 64 (each the
    // little-endian byte order of the conventional fourCC literal).
    const std::vector<RecordSpec> records{
        {{10.0F, 20.0F, 30.0F}, {0.0F, 90.0F, 0.0F}, 0, 0, 1, 3},
        {{-5.0F, 0.0F, 128.5F}, {15.0F, -45.0F, 3.5F}, 1, 1, 1, 7},
    };
    const Bytes payload = make_sprp_payload(6, {"models/a.mdl", "models\\b.mdl"}, {0, 1, 2}, records);
    std::vector<GameEntry> entries{
        other_entry({0x70, 0x72, 0x70, 0x64}, 0, Bytes{1, 2, 3, 4}), // dprp (out of scope)
        sprp_entry(6, payload),
        other_entry({0x74, 0x6c, 0x70, 0x64}, 0),                     // dplt (empty)
        other_entry({0x68, 0x6c, 0x70, 0x64}, 0),                     // dplh (empty)
    };
    const auto result = run_static_props(build_bsp(entries));
    require(!result.threw, "verified sprp fixture must parse without throwing");
    require(result.inspection.status == libresource::bsp::StaticPropStatus::parsed,
            "status must be parsed");
    require(result.inspection.game_lump_entry_count == 4, "expected four Game Lump entries");
    require(result.inspection.game_lump_entries.size() == 4, "entry list not populated");
    const auto& sprp = result.inspection.game_lump_entries[1];
    require(sprp.logical_id == "sprp", "sprp logical id must decode from the numeric value");
    require(sprp.numeric_id == 0x73707270U, "sprp numeric id must equal 0x73707270");
    require(sprp.flags == 0 && sprp.version == 6, "sprp flags/version mismatch");
    require(sprp.offset_in_bounds, "sprp payload offset must be inside the file");
    require(result.inspection.game_lump_entries[0].logical_id == "dprp" &&
            result.inspection.game_lump_entries[0].numeric_id == 0x64707270U,
            "dprp entry decoded incorrectly");
    require(result.inspection.game_lump_entries[2].logical_id == "dplt" &&
            result.inspection.game_lump_entries[3].logical_id == "dplh",
            "auxiliary entry ids decoded incorrectly");
    require(result.inspection.record_stride == 64, "v6 record stride must be 64");
    require(result.inspection.dictionary_entries == 2, "dictionary count mismatch");
    require(result.inspection.leaf_references == 3, "leaf reference count mismatch");
    require(result.inspection.declared_instances == 2 &&
            result.inspection.parsed_instances == 2 &&
            result.inspection.rejected_instances == 0,
            "instance counts mismatch");
    require(result.props.size() == 2, "expected two instances");
    require(result.props[0].model_path == "models/a.mdl", "first model path mismatch");
    require(result.props[1].model_path == "models/b.mdl",
            "backslashes in dictionary paths must normalize to slashes");
    require(result.props[0].origin[0] == 10.0F && result.props[0].origin[1] == 20.0F &&
            result.props[0].origin[2] == 30.0F, "first origin mismatch");
    require(result.props[0].angles[1] == 90.0F, "first yaw mismatch");
    require(result.props[0].skin == 3 && result.props[1].skin == 7, "skin mismatch");
    require(result.props[1].origin[0] == -5.0F && result.props[1].origin[2] == 128.5F,
            "second origin mismatch");
    require(result.props[1].angles[0] == 15.0F && result.props[1].angles[1] == -45.0F &&
            result.props[1].angles[2] == 3.5F, "second angles mismatch");
    const auto described = result.inspection.describe();
    require(contains(described, "id=sprp numeric=0x73707270"), "describe() must show id and numeric");
    require(contains(described, "Status: parsed"), "describe() must show the status");
}

void test_wrong_fourcc_byte_order_rejected() {
    // The historical byte order (73 70 72 70, i.e. the literal written
    // least-significant byte first as 's') must NOT be recognized as sprp.
    const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0}, {{{0, 0, 0}, {0, 0, 0}, 0, 0, 1, 0}});
    GameEntry entry = sprp_entry(6, payload);
    entry.id = {0x73, 0x70, 0x72, 0x70};
    const auto result = run_static_props(build_bsp({entry}));
    require(!result.threw, "wrong-byte-order entry must not throw, just not match");
    require(result.inspection.status == libresource::bsp::StaticPropStatus::no_static_props_entry,
            "wrong-byte-order fixture must be reported as missing sprp");
    require(result.props.empty(), "wrong-byte-order fixture must yield no instances");
}

void test_missing_and_empty_statuses() {
    {   // No Game Lump at all.
        const auto result = run_static_props(make_header());
        require(!result.threw, "missing Game Lump must not throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::no_game_lump,
                "expected no_game_lump");
        require(result.props.empty(), "missing Game Lump must yield no instances");
        require(contains(run_inspection(make_header()).describe(), "no_game_lump"),
                "describe() must surface no_game_lump");
    }
    {   // Game Lump without a sprp entry.
        const auto bsp = build_bsp({other_entry({0x70, 0x72, 0x70, 0x64}, 0, Bytes{9, 9})});
        const auto result = run_static_props(bsp);
        require(!result.threw, "sprp-less Game Lump must not throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::no_static_props_entry,
                "expected no_static_props_entry");
    }
    {   // Valid sprp that declares zero records.
        const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0}, {});
        const auto result = run_static_props(build_bsp({sprp_entry(6, payload)}));
        require(!result.threw, "valid empty sprp must not throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::empty_static_props,
                "expected empty_static_props");
        require(result.inspection.declared_instances == 0 &&
                result.inspection.parsed_instances == 0, "empty sprp counts must be zero");
        require(result.props.empty(), "empty sprp must yield no instances");
    }
}

void test_unsupported_versions_and_compression() {
    {   // Unknown record version.
        const Bytes payload = make_sprp_payload(7, {"models/a.mdl"}, {0},
            {{{0, 0, 0}, {0, 0, 0}, 0, 0, 1, 0}});
        const auto result = run_static_props(build_bsp({sprp_entry(7, payload)}));
        require(result.threw, "unsupported version must throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::unsupported_version,
                "expected unsupported_version");
        require(contains(result.error, "version"), "error must mention the version");
        require(run_inspection(build_bsp({sprp_entry(7, payload)})).status ==
                libresource::bsp::StaticPropStatus::unsupported_version,
                "non-throwing inspection must record unsupported_version");
    }
    {   // Compressed / flagged Game Lump entry.
        const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0}, {});
        const auto result = run_static_props(build_bsp({sprp_entry(6, payload, 1)}));
        require(result.threw, "compressed sprp must throw");
        require(result.inspection.status ==
                libresource::bsp::StaticPropStatus::unsupported_compression,
                "expected unsupported_compression");
    }
}

void test_invalid_directory() {
    {   // Entry count exceeds the lump bounds.
        Bytes directory;
        append_u32(directory, 0xFFFFFFFFU);
        Bytes bytes = make_header();
        append_lump(bytes, 35, directory);
        const auto result = run_static_props(bytes);
        require(result.threw, "oversized directory count must throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::invalid_directory,
                "expected invalid_directory for oversized count");
    }
    {   // Directory claims one entry but is truncated to just the count.
        Bytes directory;
        append_u32(directory, 1);
        Bytes bytes = make_header();
        append_lump(bytes, 35, directory);
        const auto result = run_static_props(bytes);
        require(result.threw, "truncated directory must throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::invalid_directory,
                "expected invalid_directory for truncation");
    }
    {   // sprp payload offset beyond end of file.
        GameEntry entry = sprp_entry(6, {});
        entry.synthetic_offset = true;
        entry.forced_offset = 10'000'000;
        entry.forced_length = 64;
        const auto result = run_static_props(build_bsp({entry}));
        require(result.threw, "out-of-file offset must throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::invalid_directory,
                "expected invalid_directory for bad offset");
        require(result.inspection.game_lump_entries[0].offset_in_bounds == false,
                "entry must be flagged out of bounds");
    }
    {   // sprp offset valid but length overruns the file.
        GameEntry entry = sprp_entry(6, make_sprp_payload(6, {"models/a.mdl"}, {0}, {}));
        entry.synthetic_offset = true;
        entry.forced_offset = static_cast<std::uint32_t>(kHeaderSize + 64);
        entry.forced_length = 4096;
        const auto result = run_static_props(build_bsp({entry}));
        require(result.threw, "overrunning length must throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::invalid_directory,
                "expected invalid_directory for overrunning length");
    }
}

void test_payload_structure_failures() {
    {   // Dictionary declares two names but only one is present.
        const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0},
            {{{0, 0, 0}, {0, 0, 0}, 0, 0, 1, 0}}, -1, 0, 2);
        const auto result = run_static_props(build_bsp({sprp_entry(6, payload)}));
        require(result.threw, "truncated dictionary must throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::invalid_dictionary,
                "expected invalid_dictionary");
    }
    {   // Leaf list count exceeds the payload.
        const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0, 1},
            {{{0, 0, 0}, {0, 0, 0}, 0, 0, 1, 0}}, -1, 0, -1, 4000);
        const auto result = run_static_props(build_bsp({sprp_entry(6, payload)}));
        require(result.threw, "oversized leaf list must throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::invalid_leaf_data,
                "expected invalid_leaf_data");
    }
    {   // Declared three records but only two are present.
        const std::vector<RecordSpec> records(2);
        const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0}, records, 3);
        const auto result = run_static_props(build_bsp({sprp_entry(6, payload)}));
        require(result.threw, "truncated records must throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::invalid_records,
                "expected invalid_records");
    }
    // Extra complete records used to pass the stride divisibility check.
    for (const std::uint16_t version : {4, 5, 6, 10}) {
        for (const int declared : {0, 1}) {
            const std::vector<RecordSpec> records(declared + 1);
            const auto payload = make_sprp_payload(version, {"models/a.mdl"}, {}, records, declared);
            const auto bsp = build_bsp({sprp_entry(version, payload)});
            const auto result = run_static_props(bsp);
            require(result.threw, "undeclared complete record must throw");
            const auto info = run_inspection(bsp);
            require(info.status == libresource::bsp::StaticPropStatus::unsupported_record_layout &&
                    result.inspection.status == info.status, "both APIs must report excess payload");
            require(info.declared_instances == static_cast<std::uint32_t>(declared) &&
                    info.parsed_instances == 0, "retain the declared count without parsing a prefix");
            require(contains(info.message, std::to_string(info.record_stride) + " trailing bytes"),
                    "diagnostic must count all trailing bytes");
        }
    }
    {   // Trailing bytes that do not divide into whole 64-byte records.
        const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0},
            {{{0, 0, 0}, {0, 0, 0}, 0, 0, 1, 0}}, -1, 3);
        const auto result = run_static_props(build_bsp({sprp_entry(6, payload)}));
        require(result.threw, "misaligned payload must throw");
        require(result.inspection.status ==
                libresource::bsp::StaticPropStatus::unsupported_record_layout,
                "expected unsupported_record_layout");
        require(contains(result.error, "64"), "error must mention the record stride");
    }
}

void test_record_level_rejections() {
    {   // Every record references a dictionary slot that does not exist.
        const RecordSpec bad{{0, 0, 0}, {0, 0, 0}, 5, 0, 1, 0};
        const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0}, {bad});
        const auto result = run_static_props(build_bsp({sprp_entry(6, payload)}));
        require(result.threw, "all-invalid records must throw");
        require(result.inspection.status ==
                libresource::bsp::StaticPropStatus::invalid_model_references,
                "expected invalid_model_references");
        require(result.inspection.rejected_instances == 1, "rejection must be counted");
    }
    {   // One invalid record next to one valid record: partial recovery.
        const RecordSpec bad{{0, 0, 0}, {0, 0, 0}, 9, 0, 1, 0};
        const RecordSpec good{{1, 2, 3}, {4, 5, 6}, 0, 0, 1, 11};
        const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0}, {bad, good});
        const auto result = run_static_props(build_bsp({sprp_entry(6, payload)}));
        require(!result.threw, "partially valid records must not throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::parsed,
                "partial recovery must report parsed");
        require(result.inspection.rejected_instances == 1 &&
                result.inspection.parsed_instances == 1, "rejection/parsed counts mismatch");
        require(result.props.size() == 1 && result.props[0].skin == 11,
                "the valid record must survive");
        require(contains(result.inspection.message, "rejected 1 of 2"),
                "inspection message must summarize rejections");
    }
    {   // Leaf range outside the leaf list is rejected per record.
        const RecordSpec bad{{0, 0, 0}, {0, 0, 0}, 0, 5, 5, 0};
        const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0, 1}, {bad});
        const auto result = run_static_props(build_bsp({sprp_entry(6, payload)}));
        require(result.threw, "all-leaf-invalid records must throw");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::invalid_leaf_data,
                "expected invalid_leaf_data for leaf range rejections");
    }
    {   // Non-finite origin is rejected; the valid record survives.
        RecordSpec not_finite;
        not_finite.origin = {0.0F, 0.0F, std::nanf("")};
        not_finite.model_index = 0;
        not_finite.leaf_count = 1;
        const RecordSpec good{{1, 1, 1}, {0, 0, 0}, 0, 0, 1, 2};
        const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0}, {not_finite, good});
        const auto result = run_static_props(build_bsp({sprp_entry(6, payload)}));
        require(!result.threw, "non-finite record must be rejected, not fatal");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::parsed &&
                result.inspection.rejected_instances == 1 &&
                result.props.size() == 1, "non-finite record rejection mismatch");
    }
}

void test_version_record_layouts() {
    for (const std::uint16_t version : {4, 5, 6, 10}) {
        const RecordSpec spec{{7.5F, -7.5F, 0.25F}, {1.0F, 2.0F, 3.0F}, 0, 0, 1, 42};
        const Bytes payload = make_sprp_payload(version, {"models/v.mdl"}, {0}, {spec});
        const auto result = run_static_props(build_bsp({sprp_entry(version, payload)}));
        require(!result.threw, "supported version must parse");
        require(result.inspection.status == libresource::bsp::StaticPropStatus::parsed,
                "supported version must report parsed");
        const std::uint32_t expected_stride =
            version == 4 ? 56 : version == 5 ? 60 : version == 6 ? 64 : 72;
        require(result.inspection.record_stride == expected_stride, "stride mismatch");
        require(result.props.size() == 1 && result.props[0].skin == 42 &&
                result.props[0].origin[0] == 7.5F && result.props[0].angles[2] == 3.0F,
                "record fields mismatch for supported version");
    }
}

void test_unrelated_entries_not_fatal() {
    // A dprp entry with an out-of-file offset must not break sprp parsing;
    // it is recorded and flagged instead.
    GameEntry dprp = other_entry({0x70, 0x72, 0x70, 0x64}, 0);
    dprp.synthetic_offset = true;
    dprp.forced_offset = 9'000'000;
    dprp.forced_length = 128;
    const Bytes payload = make_sprp_payload(6, {"models/a.mdl"}, {0},
        {{{4, 5, 6}, {0, 0, 0}, 0, 0, 1, 0}});
    const auto result = run_static_props(build_bsp({dprp, sprp_entry(6, payload)}));
    require(!result.threw, "unrelated broken entry must not be fatal");
    require(result.inspection.status == libresource::bsp::StaticPropStatus::parsed &&
            result.props.size() == 1, "sprp must still parse");
    require(!result.inspection.game_lump_entries[0].offset_in_bounds,
                "broken dprp entry must be flagged out of bounds");
    require(result.inspection.game_lump_entries[1].offset_in_bounds,
            "sprp entry must be in bounds");
}
} // namespace

int main() {
    try {
        test_verified_fourcc_success();
        test_wrong_fourcc_byte_order_rejected();
        test_missing_and_empty_statuses();
        test_unsupported_versions_and_compression();
        test_invalid_directory();
        test_payload_structure_failures();
        test_record_level_rejections();
        test_version_record_layouts();
        test_unrelated_entries_not_fatal();
    } catch (const std::exception& error) {
        std::cerr << "static-prop tests failed: " << error.what() << '\n';
        return 1;
    }
    return 0;
}
