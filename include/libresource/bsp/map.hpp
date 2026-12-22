#pragma once

#include "libresource/runtime/entities.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <limits>
#include <optional>
#include <stop_token>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace libresource::bsp {

inline constexpr std::size_t kLumpCount = 64;

struct LumpInfo {
    std::uint32_t offset{};
    std::uint32_t length{};
    std::int32_t version{};
    std::uint32_t four_cc{};
    std::string name;
    std::uint32_t record_size{};
    [[nodiscard]] std::uint32_t record_count() const noexcept {
        const auto data_length = four_cc != 0 ? four_cc : length;
        return record_size == 0 ? 0 : data_length / record_size;
    }
    [[nodiscard]] std::uint32_t trailing_bytes() const noexcept {
        const auto data_length = four_cc != 0 ? four_cc : length;
        return record_size == 0 ? 0 : data_length % record_size;
    }
};

struct Entity {
    std::unordered_map<std::string, std::string> properties;
    // Output keys may repeat and their order determines equal-time delivery.
    std::vector<std::pair<std::string, std::string>> outputs;
    [[nodiscard]] std::string value(const std::string& key) const;
};

struct MaterialReference {
    std::string name;
    std::string game_path;
    std::uint32_t face_count{};
};

struct PropLightingLocation {
    std::optional<std::array<float, 3>> origin;
    std::optional<std::uint16_t> fallback_leaf;
};

struct StaticPropInstance {
    std::string model_path;
    std::array<float, 3> origin{};
    std::array<float, 3> angles{}; // Source pitch, yaw, roll in degrees
    std::int32_t skin{};
    PropLightingLocation lighting{};
    runtime::EntityId owner{};
};

// Outcome of inspecting the BSP Game Lump static-prop (sprp) payload. A valid
// empty result (empty_static_props) is distinct from every decoding failure.
enum class StaticPropStatus {
    parsed,                     // sprp payload decoded; see parsed/rejected counts
    no_game_lump,               // BSP has no Game Lump (lump 35 is empty)
    no_static_props_entry,      // Game Lump exists but contains no sprp entry
    empty_static_props,         // sprp exists and is valid but declares zero records
    unsupported_version,        // static-prop record version is not supported
    unsupported_compression,    // sprp entry uses the compressed Game Lump flag
    unsupported_record_layout,  // payload does not divide into whole records
    invalid_directory,          // invalid or truncated Game Lump directory
    invalid_dictionary,         // invalid model dictionary block
    invalid_leaf_data,          // invalid leaf reference block
    invalid_records,            // invalid or truncated static prop records
    invalid_model_references,   // every record referenced an invalid dictionary slot
    decode_failure              // other decoding failure (see message)
};

// Human-readable one-word status label, e.g. "parsed", "invalid_records".
[[nodiscard]] const char* static_prop_status_name(StaticPropStatus status) noexcept;

// One Game Lump directory entry as stored in the BSP.
struct GameLumpEntryInfo {
    std::string logical_id;     // fourCC characters in logical order, e.g. "sprp"
    std::uint32_t numeric_id{}; // little-endian file integer, e.g. 0x73707270 for sprp
    std::uint16_t flags{};
    std::uint16_t version{};
    std::uint32_t file_offset{}; // absolute offset from the start of the BSP file
    std::uint32_t file_length{};
    bool offset_in_bounds{};     // offset + length fits inside the file
};

// Structured companion result for Map::static_props / Map::inspect_static_props.
struct StaticPropInspection {
    StaticPropStatus status{StaticPropStatus::decode_failure};
    std::string message;                  // human-readable detail / first failure reason
    bool game_lump_present{};
    std::uint32_t game_lump_entry_count{};
    std::vector<GameLumpEntryInfo> game_lump_entries;
    bool static_props_entry_found{};
    std::uint16_t static_props_flags{};
    std::uint16_t static_props_version{};
    std::uint32_t record_stride{};
    std::uint32_t dictionary_entries{};
    std::uint32_t leaf_references{};
    std::uint32_t declared_instances{};
    std::uint32_t parsed_instances{};
    std::uint32_t rejected_instances{};
    // Multi-line [BSP]/[GameLump]/[StaticProps] diagnostic report.
    [[nodiscard]] std::string describe() const;
};

struct PlayerSpawnPoint {
    std::array<float, 3> origin{};
    float yaw_degrees{};
    std::string classname;
};

inline constexpr std::uint32_t kContentsSolid = 0x00000001U;
inline constexpr std::uint32_t kContentsPlayerClip = 0x00010000U;
inline constexpr std::uint32_t kPlayerCollisionMask = kContentsSolid | kContentsPlayerClip;

struct TraceResult {
    float fraction{1.0F};
    std::array<float, 3> end_position{};
    std::array<float, 3> plane_normal{};
    std::uint32_t contents{};
    std::uint32_t brush_index{std::numeric_limits<std::uint32_t>::max()};
    bool hit{};
    bool start_solid{};
};

// Read-only parser for Valve Source BSP files (VBSP). Source LZMA-compressed
// lumps are decoded when built with liblzma; other lump data remains read-only.
class Map {
public:
    static Map open(const std::filesystem::path& file);
    // Parses a BSP held in memory, e.g. one read from a VPK archive.
    static Map from_bytes(std::span<const std::uint8_t> bytes, const std::filesystem::path& source_name);
    static Map from_bytes(std::vector<std::uint8_t> bytes, const std::filesystem::path& source_name);

    [[nodiscard]] std::uint32_t version() const noexcept { return version_; }
    [[nodiscard]] std::int32_t revision() const noexcept { return revision_; }
    [[nodiscard]] const std::array<LumpInfo, kLumpCount>& lumps() const noexcept { return lumps_; }
    [[nodiscard]] const std::vector<Entity>& entities() const noexcept { return entities_; }
    [[nodiscard]] std::span<const std::uint8_t> lump_bytes(std::size_t index) const;
    [[nodiscard]] std::vector<std::string> face_materials() const;
    [[nodiscard]] std::vector<MaterialReference> materials() const;
    // Parses the sprp Game Lump. When inspection is provided it is filled with
    // structured diagnostics even when parsing throws. Structural failures throw
    // std::runtime_error; record-level rejections are counted, not thrown.
    [[nodiscard]] std::vector<StaticPropInstance> static_props(
        std::optional<std::uint32_t> visibility_cluster = std::nullopt,
        StaticPropInspection* inspection = nullptr) const;
    // Non-throwing companion inspection used by diagnostics and CLI tooling.
    [[nodiscard]] StaticPropInspection inspect_static_props() const;
    // Returns recognized Source player start entities with parsed origin and yaw.
    [[nodiscard]] std::vector<PlayerSpawnPoint> player_spawn_points() const;
    // Builds and caches world-model collision bounds/BVH before interactive movement.
    void prepare_collision_index(std::stop_token cancellation = {}) const;
    // Sweeps an axis-aligned hull through world-model solid/player-clip BSP brushes.
    [[nodiscard]] TraceResult trace_hull(const std::array<float, 3>& start,
        const std::array<float, 3>& end, const std::array<float, 3>& mins,
        const std::array<float, 3>& maxs, std::uint32_t contents_mask = kPlayerCollisionMask,
        float collision_epsilon = 1.0F / 32.0F) const;
    [[nodiscard]] std::vector<std::uint32_t> visible_faces(std::uint32_t cluster) const;
    [[nodiscard]] const std::filesystem::path& file_path() const noexcept { return file_path_; }

private:
    struct CollisionIndex;
    static Map parse_owned(std::vector<std::uint8_t> bytes, const std::filesystem::path& source_name);

    std::shared_ptr<CollisionIndex> collision_index_;
    std::filesystem::path file_path_;
    std::uint32_t version_{};
    std::int32_t revision_{};
    std::array<LumpInfo, kLumpCount> lumps_{};
    std::vector<Entity> entities_;
    std::vector<std::uint8_t> file_bytes_;
    std::array<std::vector<std::uint8_t>, kLumpCount> decoded_lumps_;
};

} // namespace libresource::bsp
