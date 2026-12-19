#pragma once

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
    [[nodiscard]] std::string value(const std::string& key) const;
};

struct MaterialReference {
    std::string name;
    std::string game_path;
    std::uint32_t face_count{};
};

struct StaticPropInstance {
    std::string model_path;
    std::array<float, 3> origin{};
    std::array<float, 3> angles{}; // Source pitch, yaw, roll in degrees
    std::int32_t skin{};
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
    [[nodiscard]] std::vector<StaticPropInstance> static_props(std::optional<std::uint32_t> visibility_cluster = std::nullopt) const;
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
