#include "libresource/model/scene.hpp"

#include "libresource/bsp/ambient.hpp"
#include "libresource/filesystem/game_filesystem.hpp"
#include "libresource/material/keyvalues.hpp"
#include "libresource/texture/vtf.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace libresource::model {
namespace {
std::array<float, 3> rotate(const std::array<float, 3>& value, const std::array<float, 3>& angles) {
    constexpr float kRadians = 0.01745329251994329577F;
    const float pitch = angles[0] * kRadians;
    const float yaw = angles[1] * kRadians;
    const float roll = angles[2] * kRadians;
    const float sp = std::sin(pitch), cp = std::cos(pitch);
    const float sy = std::sin(yaw), cy = std::cos(yaw);
    const float sr = std::sin(roll), cr = std::cos(roll);
    return {
        (cp * cy) * value[0] + (sr * sp * cy - cr * sy) * value[1] + (cr * sp * cy + sr * sy) * value[2],
        (cp * sy) * value[0] + (sr * sp * sy + cr * cy) * value[1] + (cr * sp * sy - sr * cy) * value[2],
        (-sp) * value[0] + (sr * cp) * value[1] + (cr * cp) * value[2]
    };
}

std::string safe_name(std::string name) {
    for (auto& ch : name)
        if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '-' || ch == '.')) ch = '_';
    return name.empty() ? "prop" : name;
}
std::string bsp_material_id(std::size_t index, const bsp::MaterialSlot& material) {
    return "bsp_" + std::to_string(index) + "_" + safe_name(material.name.empty() ? "fallback" : material.name);
}
std::string model_material_id(const Mesh& mesh) {
    return "mdl_" + safe_name(mesh.material_name.empty() ? "unassigned" : mesh.material_name);
}

std::string lower_ascii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}

std::string normalize_material_script_path(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    const auto lowercase = lower_ascii(path);
    if (lowercase.starts_with("materials/")) path.erase(0, 10);
    auto extension = lower_ascii(path);
    if (extension.ends_with(".vmt")) path.resize(path.size() - 4);
    return "materials/" + path + ".vmt";
}

class VmtDocumentCache {
public:
    const material::KeyValues& read(filesystem::GameFileSystem& game_files, const std::string& path) {
        std::lock_guard lock(mutex_);
        const auto normalized_path = normalize_material_script_path(path);
        const auto key = lower_ascii(normalized_path);
        if (const auto found = documents_.find(key); found != documents_.end()) return found->second;
        const auto bytes = game_files.read(normalized_path);
        if (!bytes) throw std::runtime_error("VMT is missing: " + normalized_path);
        std::string source(bytes->begin(), bytes->end());
        if (const auto nul = source.find('\0'); nul != std::string::npos) source.resize(nul);
        return documents_.emplace(key, material::KeyValues::parse(source)).first->second;
    }
private:
    std::mutex mutex_;
    std::unordered_map<std::string, material::KeyValues> documents_;
};

class VtfTextureCache {
public:
    template<class Loader>
    std::shared_ptr<const texture::RgbaTexture> get_or_load(
        const std::string& path, std::uint32_t max_dimension, texture::MipSelection selection, Loader&& loader) {
        const auto key = cache_key(path, max_dimension) + (selection == texture::MipSelection::chain ? "#chain" : "#single");
        std::shared_future<std::shared_ptr<const texture::RgbaTexture>> future;
        std::shared_ptr<std::promise<std::shared_ptr<const texture::RgbaTexture>>> producer;
        {
            std::lock_guard lock(mutex_);
            if (const auto cached = textures_.find(key); cached != textures_.end()) return cached->second;
            if (const auto loading = in_flight_.find(key); loading != in_flight_.end()) {
                future = loading->second;
            } else {
                producer = std::make_shared<std::promise<std::shared_ptr<const texture::RgbaTexture>>>();
                future = producer->get_future().share();
                in_flight_.emplace(key, future);
            }
        }
        if (!producer) return future.get();

        try {
            auto image = std::make_shared<const texture::RgbaTexture>(loader());
            {
                std::lock_guard lock(mutex_);
                constexpr std::size_t cache_budget = 32U * 1024U * 1024U;
                if (image->byte_size() <= cache_budget - cached_bytes_) {
                    try {
                        const auto [cached, inserted] = textures_.try_emplace(key, image);
                        if (inserted) cached_bytes_ += cached->second->byte_size();
                    } catch (const std::bad_alloc&) {
                        // The cache is opportunistic; inability to retain an image must not fail rendering.
                    }
                }
                in_flight_.erase(key);
                producer->set_value(image);
            }
            return image;
        } catch (...) {
            {
                std::lock_guard lock(mutex_);
                in_flight_.erase(key);
            }
            producer->set_exception(std::current_exception());
            throw;
        }
    }
private:
    static std::string cache_key(const std::string& path, std::uint32_t max_dimension) {
        return lower_ascii(path) + "#mip-limit=" + std::to_string(max_dimension);
    }
    std::mutex mutex_;
    std::unordered_map<std::string, std::shared_ptr<const texture::RgbaTexture>> textures_;
    std::unordered_map<std::string,
        std::shared_future<std::shared_ptr<const texture::RgbaTexture>>> in_flight_;
    std::size_t cached_bytes_{};
};

std::optional<std::string> find_vmt_diffuse_path(
    filesystem::GameFileSystem& game_files, VmtDocumentCache& cache, const std::string& vmt_path,
    std::unordered_set<std::string>& visited, unsigned depth,
    std::string* no_texture_reason) {
    if (depth > 16) throw std::runtime_error("VMT include nesting exceeds 16 levels");
    const auto normalized_path = normalize_material_script_path(vmt_path);
    if (!visited.insert(lower_ascii(normalized_path)).second)
        throw std::runtime_error("cyclic VMT include: " + normalized_path);
    const auto& parsed = cache.read(game_files, normalized_path);
    auto base_texture = parsed.base_texture();
    if (base_texture.empty()) {
        const auto* secondary_texture = parsed.find("$basetexture2");
        if (secondary_texture && !secondary_texture->is_object()) base_texture = secondary_texture->value;
    }
    if (!base_texture.empty()) return base_texture;

    const auto* include = parsed.find("include");
    if (!include || include->is_object() || include->value.empty()) {
        if (no_texture_reason && lower_ascii(parsed.shader_name()) == "water")
            *no_texture_reason = "Water shader (reflection/refraction; diffuse water rendering unsupported)";
        return std::nullopt;
    }
    return find_vmt_diffuse_path(game_files, cache, include->value, visited, depth + 1, no_texture_reason);
}

std::string find_vmt_shader_name(
    filesystem::GameFileSystem& game_files, VmtDocumentCache& cache, const std::string& vmt_path,
    std::unordered_set<std::string>& visited, unsigned depth) {
    if (depth > 16) throw std::runtime_error("VMT include nesting exceeds 16 levels");
    const auto normalized_path = normalize_material_script_path(vmt_path);
    if (!visited.insert(lower_ascii(normalized_path)).second)
        throw std::runtime_error("cyclic VMT include: " + normalized_path);
    const auto& parsed = cache.read(game_files, normalized_path);
    const auto shader = lower_ascii(parsed.shader_name());
    if (shader != "patch") return shader;
    const auto* include = parsed.find("include");
    if (!include || include->is_object() || include->value.empty()) return shader;
    return find_vmt_shader_name(game_files, cache, include->value, visited, depth + 1);
}

std::optional<std::string> find_vmt_scalar_property(
    filesystem::GameFileSystem& game_files, VmtDocumentCache& cache,
    const std::string& vmt_path, const std::string& property_name,
    std::unordered_set<std::string>& visited, unsigned depth) {
    if (depth > 16) throw std::runtime_error("VMT include nesting exceeds 16 levels");
    const auto normalized_path = normalize_material_script_path(vmt_path);
    if (!visited.insert(lower_ascii(normalized_path)).second)
        throw std::runtime_error("cyclic VMT include: " + normalized_path);
    const auto& parsed = cache.read(game_files, normalized_path);
    const auto* replacements = parsed.find("replace");
    if (replacements && replacements->is_object()) {
        const auto normalized_property = lower_ascii(property_name);
        const auto replacement = std::find_if(replacements->children.begin(), replacements->children.end(),
            [&](const material::KeyValue& entry) { return lower_ascii(entry.key) == normalized_property; });
        if (replacement != replacements->children.end() && !replacement->is_object() && !replacement->value.empty())
            return replacement->value;
    }
    if (const auto* property = parsed.find(property_name);
        property && !property->is_object() && !property->value.empty()) return property->value;
    const auto* include = parsed.find("include");
    if (!include || include->is_object() || include->value.empty()) return std::nullopt;
    return find_vmt_scalar_property(game_files, cache, include->value, property_name, visited, depth + 1);
}

std::optional<std::string> find_vmt_secondary_texture_path(
    filesystem::GameFileSystem& game_files, VmtDocumentCache& cache, const std::string& vmt_path,
    std::unordered_set<std::string>& visited, unsigned depth) {
    if (depth > 16) throw std::runtime_error("VMT include nesting exceeds 16 levels");
    const auto normalized_path = normalize_material_script_path(vmt_path);
    if (!visited.insert(lower_ascii(normalized_path)).second)
        throw std::runtime_error("cyclic VMT include: " + normalized_path);
    const auto& parsed = cache.read(game_files, normalized_path);
    if (const auto* texture = parsed.find("$basetexture2"); texture && !texture->is_object() && !texture->value.empty())
        return texture->value;
    const auto* include = parsed.find("include");
    if (!include || include->is_object() || include->value.empty()) return std::nullopt;
    return find_vmt_secondary_texture_path(game_files, cache, include->value, visited, depth + 1);
}

std::optional<texture::RgbaTexture> load_vtf_texture_path(
    filesystem::GameFileSystem& game_files, VtfTextureCache& cache, std::string base_texture,
    std::string* no_texture_reason, std::string* resolved_vtf_path,
    std::uint32_t max_decoded_dimension = 0, texture::MipSelection selection = texture::MipSelection::single) {
    std::replace(base_texture.begin(), base_texture.end(), '\\', '/');
    auto lowercase = lower_ascii(base_texture);
    if (lowercase.starts_with("materials/")) {
        base_texture.erase(0, 10);
        lowercase.erase(0, 10);
    }
    if (lowercase.starts_with("_rt_")) {
        if (no_texture_reason) *no_texture_reason = "engine render target";
        return std::nullopt;
    }
    if (lowercase.ends_with(".vtf")) base_texture.resize(base_texture.size() - 4);
    const auto vtf_path = "materials/" + base_texture + ".vtf";
    if (resolved_vtf_path) *resolved_vtf_path = vtf_path;
    const auto decoded = cache.get_or_load(vtf_path, max_decoded_dimension, selection, [&] {
        const auto vtf_bytes = game_files.read(vtf_path);
        if (!vtf_bytes) throw std::runtime_error("VTF is missing: " + vtf_path);
        return texture::decode_vtf(*vtf_bytes, max_decoded_dimension, selection);
    });
    return *decoded;
}

// The sky shader can use half-height side images, with their final row
// extended below the horizon. A shared transform on the square caps must
// not crop them. Only the axis-aligned, origin-relative scale is supported.
float sky_vertical_scale(const std::optional<std::string>& transform) {
    if (!transform) return 1.0F;
    std::istringstream in(lower_ascii(*transform));
    std::string token;
    float scale = 1.0F;
    while (in >> token) {
        float x{}, y{};
        if (!(in >> x)) throw std::runtime_error("invalid sky texture transform");
        if (token == "rotate" && x == 0) continue;
        if (!(in >> y)) throw std::runtime_error("invalid sky texture transform");
        if ((token == "center" || token == "translate") && x == 0 && y == 0) continue;
        if (token != "scale" || x != 1 || !std::isfinite(y) || y <= 0)
            throw std::runtime_error("unsupported sky texture transform");
        scale = y;
    }
    return scale;
}

SkyCubemap load_sky(const std::string& name, filesystem::GameFileSystem& files,
                    VmtDocumentCache& scripts, VtfTextureCache& images, std::uint32_t limit) {
    if (name.empty()) throw std::runtime_error("missing worldspawn skyname");
    // Cube axes are (-worldY, worldZ, worldX). All faces use top-left image origins.
    constexpr std::array suffix{"ft", "bk", "up", "dn", "rt", "lf"};
    std::array<texture::RgbaTexture, 6> faces;
    std::array<float, 6> scales{};
    SkyCubemap cube;
    for (std::size_t i = 0; i < faces.size(); ++i) {
        const auto path = "skybox/" + name + suffix[i];
        std::unordered_set<std::string> visited;
        const auto base = find_vmt_scalar_property(files, scripts, path, "$basetexture", visited, 0);
        if (!base || base->empty()) throw std::runtime_error(path + ": missing LDR $basetexture");
        auto image = load_vtf_texture_path(files, images, *base, nullptr, nullptr, limit);
        if (!image || image->width > limit || image->height > limit)
            throw std::runtime_error(path + ": no usable sky texture within preview resolution");
        visited.clear();
        scales[i] = i == 2 || i == 3 ? 1.0F : sky_vertical_scale(
            find_vmt_scalar_property(files, scripts, path, "$basetexturetransform", visited, 0));
        cube.size = std::max({cube.size, image->width, image->height});
        faces[i] = std::move(*image);
    }

    const auto side = cube.size;
    cube.pixels.resize(std::size_t{6} * side * side * 4);
    for (std::size_t i = 0; i < faces.size(); ++i) {
        const auto& face = faces[i];
        for (std::uint32_t y = 0; y < side; ++y) {
            const double v = std::min(1.0, (y + 0.5) * scales[i] / side);
            const auto sy = std::min(face.height - 1, static_cast<std::uint32_t>(v * face.height));
            auto* row = cube.pixels.data() + (i * side + y) * side * 4;
            const auto* source = face.pixels.data() + sy * face.width * 4;
            if (face.width == side) std::copy_n(source, side * 4, row);
            else for (std::uint32_t x = 0; x < side; ++x) {
                const auto sx = (2 * x + 1) * face.width / (2 * side);
                std::copy_n(source + sx * 4, 4, row + x * 4);
            }
        }
    }
    return cube;
}

std::optional<texture::RgbaTexture> load_vmt_base_texture(
    filesystem::GameFileSystem& game_files, VmtDocumentCache& cache, VtfTextureCache& texture_cache,
    const std::string& vmt_path,
    std::string* no_texture_reason = nullptr, std::string* resolved_vtf_path = nullptr,
    std::uint32_t max_decoded_dimension = 0, texture::MipSelection selection = texture::MipSelection::single) {
    std::unordered_set<std::string> visited;
    const auto base_texture_path = find_vmt_diffuse_path(game_files, cache, vmt_path, visited, 0, no_texture_reason);
    if (!base_texture_path) {
        if (no_texture_reason && no_texture_reason->empty())
            *no_texture_reason = "VMT/Patch chain has no base texture";
        return std::nullopt;
    }
    return load_vtf_texture_path(game_files, texture_cache, *base_texture_path, no_texture_reason,
                                 resolved_vtf_path, max_decoded_dimension, selection);
}

std::optional<texture::RgbaTexture> load_vmt_base_texture2(
    filesystem::GameFileSystem& game_files, VmtDocumentCache& cache, VtfTextureCache& texture_cache,
    const std::string& vmt_path,
    std::string* resolved_vtf_path = nullptr, std::uint32_t max_decoded_dimension = 0) {
    std::unordered_set<std::string> visited;
    const auto base_texture_path = find_vmt_secondary_texture_path(game_files, cache, vmt_path, visited, 0);
    if (!base_texture_path) return std::nullopt;
    return load_vtf_texture_path(game_files, texture_cache, *base_texture_path, nullptr,
                                 resolved_vtf_path, max_decoded_dimension, texture::MipSelection::chain);
}

// VMT byte colors use braces; normalized colors use square brackets.
std::optional<std::array<std::uint8_t, 3>> water_color(const std::string& value) {
    std::istringstream in(value);
    char open{}, close{};
    std::array<float, 3> rgb{};
    if (!(in >> open >> rgb[0] >> rgb[1] >> rgb[2] >> close) ||
        !((open == '{' && close == '}') || (open == '[' && close == ']')) ||
        !(in >> std::ws).eof()) return std::nullopt;
    const float maximum = open == '{' ? 255.0F : 1.0F;
    std::array<std::uint8_t, 3> bytes{};
    for (std::size_t i = 0; i < rgb.size(); ++i) {
        if (!std::isfinite(rgb[i]) || rgb[i] < 0 || rgb[i] > maximum) return std::nullopt;
        bytes[i] = static_cast<std::uint8_t>(std::lround(rgb[i] * 255.0F / maximum));
    }
    return bytes;
}

struct MaterialRenderSettings {
    WaterSide water{WaterSide::none};
    MaterialLighting lighting{MaterialLighting::scene};
    std::uint8_t alpha_test{};
    float alpha_test_reference{};
    std::uint8_t translucent{};
};

MaterialRenderSettings load_vmt_render_settings(
    filesystem::GameFileSystem& game_files, VmtDocumentCache& cache, const std::string& vmt_path, bool realtime) {
    MaterialRenderSettings settings;
    std::unordered_set<std::string> visited;
    const auto shader = find_vmt_shader_name(game_files, cache, vmt_path, visited, 0);
    if (realtime && shader == "water") {
        visited.clear();
        const auto above = find_vmt_scalar_property(game_files, cache, vmt_path, "$abovewater", visited, 0);
        settings.water = above && (*above == "0" || lower_ascii(*above) == "false")
            ? WaterSide::below : WaterSide::above;
        settings.translucent = 1;
        return settings;
    }
    if (shader == "unlitgeneric") {
        settings.alpha_test_reference = 0.7F;
        settings.lighting = MaterialLighting::unlit;
    }
    visited.clear();
    if (const auto value = find_vmt_scalar_property(game_files, cache, vmt_path, "$alphatest", visited, 0)) {
        const auto normalized = lower_ascii(*value);
        settings.alpha_test = normalized == "1" || normalized == "true" || normalized == "yes";
    }
    visited.clear();
    if (const auto value = find_vmt_scalar_property(game_files, cache, vmt_path, "$translucent", visited, 0)) {
        const auto normalized = lower_ascii(*value);
        settings.translucent = normalized == "1" || normalized == "true" || normalized == "yes";
    }
    if (shader == "vertexlitgeneric" && !settings.translucent && !settings.alpha_test) {
        visited.clear();
        if (const auto value = find_vmt_scalar_property(game_files, cache, vmt_path, "$selfillum", visited, 0)) {
            const auto flag = lower_ascii(*value);
            if (flag == "1" || flag == "true" || flag == "yes") {
                visited.clear();
                if (!find_vmt_scalar_property(game_files, cache, vmt_path, "$selfillummask", visited, 0))
                    settings.lighting = MaterialLighting::self_illum_alpha;
            }
        }
    }
    visited.clear();
    if (const auto value = find_vmt_scalar_property(game_files, cache, vmt_path, "$alphatestreference", visited, 0)) {
        std::size_t parsed_chars = 0;
        const float reference = std::stof(*value, &parsed_chars);
        if (parsed_chars != value->size() || !std::isfinite(reference) || reference < 0.0F || reference > 1.0F)
            throw std::runtime_error("VMT $alphatestreference must be between 0 and 1");
        settings.alpha_test_reference = reference;
    }
    return settings;
}

void write_texture_ppm(const std::filesystem::path& path, const texture::RgbaTexture& image) {
    const auto expected = static_cast<std::uint64_t>(image.width) * image.height * 4;
    if (image.width == 0 || image.height == 0 || expected != image.pixels.size())
        throw std::runtime_error("decoded texture has an invalid pixel buffer");
    std::ofstream output(path, std::ios::binary);
    if (!output) throw std::runtime_error("cannot create PPM texture: " + path.string());
    output << "P6\n" << image.width << ' ' << image.height << "\n255\n";
    for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
        output.put(static_cast<char>(image.pixels[i]));
        output.put(static_cast<char>(image.pixels[i + 1]));
        output.put(static_cast<char>(image.pixels[i + 2]));
    }
    if (!output) throw std::runtime_error("failed while writing PPM texture: " + path.string());
}
}

std::vector<PlacedModel> load_static_prop_models(
    filesystem::GameFileSystem& game_files, const std::vector<bsp::StaticPropInstance>& static_props,
    std::stop_token cancellation, StaticPropLoadStats* stats) {
    if (stats) *stats = {};
    struct ModelRequest {
        std::string path;
        std::int32_t skin{};
    };
    std::vector<ModelRequest> requests;
    std::unordered_map<std::string, std::size_t> request_indices;
    request_indices.reserve(static_props.size());
    for (const auto& prop : static_props) {
        if ((requests.size() & 0xFFU) == 0 && cancellation.stop_requested())
            throw std::runtime_error("static-prop model loading cancelled");
        // Normalize separators before deduplication so the same asset requested
        // with either separator style maps onto one request.
        std::string normalized = prop.model_path;
        std::replace(normalized.begin(), normalized.end(), '\\', '/');
        auto key = normalized + "#skin=" + std::to_string(prop.skin);
        if (request_indices.emplace(key, requests.size()).second)
            requests.push_back({std::move(normalized), prop.skin});
    }
    if (stats) {
        stats->instances_found = static_props.size();
        stats->unique_requests = requests.size();
    }
    std::cerr << "[Models] Static prop instances found: " << static_props.size() << '\n'
              << "[Models] Unique model/skin requests: " << requests.size() << '\n';
    const bool verbose = [] {
        const char* value = std::getenv("LIBRESOURCE_DEBUG_MODELS");
        return value != nullptr && std::string_view(value) == "1";
    }();

    std::vector<std::shared_ptr<const StaticModel>> loaded_models(requests.size());
    std::vector<std::string> load_errors(requests.size());
    std::vector<std::string> loaded_notes(requests.size());
    std::atomic<std::size_t> next_request{};
    std::exception_ptr worker_exception;
    std::mutex exception_mutex;
    const auto worker = [&] {
        for (;;) {
            if (cancellation.stop_requested()) return;
            const auto index = next_request.fetch_add(1, std::memory_order_relaxed);
            if (index >= requests.size()) return;
            const auto& request = requests[index];
            try {
                if (request.skin < 0)
                    throw LoadError("invalid-skin", "static-prop has a negative skin family");
                const auto lower_ascii_of = [](std::string value) {
                    std::transform(value.begin(), value.end(), value.begin(),
                                   [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                    return value;
                };
                std::string mdl_path = request.path;
                const auto lower_path = lower_ascii_of(mdl_path);
                if (lower_path.ends_with(".mdl.mdl"))
                    throw LoadError("invalid-model-path",
                                    "static-prop model path has a repeated .mdl extension: " + request.path);
                const std::string extension = std::filesystem::path(mdl_path).extension().string();
                if (extension.empty()) {
                    // A dictionary entry without a suffix names the .mdl asset.
                    mdl_path += ".mdl";
                } else if (!lower_path.ends_with(".mdl")) {
                    throw LoadError("invalid-model-path",
                                    "static-prop model path does not end in .mdl: " + request.path);
                }
                const auto read_first = [&](const std::vector<std::string>& candidates,
                                            const char* missing_category, const char* label,
                                            std::size_t* matched_index) {
                    std::string tried;
                    for (std::size_t candidate = 0; candidate < candidates.size(); ++candidate) {
                        if (!tried.empty()) tried += ", ";
                        tried += candidates[candidate];
                        if (auto bytes = game_files.read(candidates[candidate])) {
                            *matched_index = candidate;
                            return bytes;
                        }
                    }
                    throw LoadError(missing_category,
                                    std::string(label) + " is missing (tried: " + tried + ")");
                };
                // Some dictionaries omit the leading "models/" prefix; retry
                // with it instead of manufacturing other paths.
                std::vector<std::string> mdl_candidates{mdl_path};
                if (lower_ascii_of(mdl_path).rfind("models/", 0) != 0)
                    mdl_candidates.push_back("models/" + mdl_path);
                std::size_t mdl_candidate = 0;
                const auto mdl_bytes = read_first(mdl_candidates, "missing-mdl", "MDL", &mdl_candidate);
                const std::filesystem::path resolved_model(mdl_candidates[mdl_candidate]);
                const auto stem = resolved_model.parent_path() / resolved_model.stem();
                const auto stem_string = stem.generic_string();
                std::vector<std::string> vvd_candidates{stem_string + ".vvd"};
                std::size_t vvd_candidate = 0;
                const auto vvd_bytes = read_first(vvd_candidates, "missing-vvd", "VVD", &vvd_candidate);
                // VTX companion naming varies by toolchain; try the common
                // suffixes before failing.
                std::vector<std::string> vtx_candidates;
                vtx_candidates.reserve(5);
                for (const char* suffix : {".dx90.vtx", ".dx80.vtx", ".dx70.vtx", ".sw.vtx", ".vtx"})
                    vtx_candidates.emplace_back(stem_string + suffix);
                std::size_t vtx_candidate = 0;
                const auto vtx_bytes = read_first(vtx_candidates, "missing-vtx", "VTX", &vtx_candidate);
                auto model = load_static_model(*mdl_bytes, *vvd_bytes, *vtx_bytes,
                                               static_cast<std::uint32_t>(request.skin));
                for (auto& mesh : model.meshes) {
                    if (mesh.alternate_vmt_paths.empty() || game_files.read(mesh.material_vmt_path)) continue;
                    for (const auto& path : mesh.alternate_vmt_paths) {
                        if (game_files.read(path)) {
                            mesh.material_vmt_path = path;
                            break;
                        }
                    }
                }
                loaded_models[index] = std::make_shared<const StaticModel>(std::move(model));
                loaded_notes[index] = "via " + mdl_candidates[mdl_candidate] + ", " +
                    vvd_candidates[vvd_candidate] + ", " + vtx_candidates[vtx_candidate];
            } catch (const LoadError& error) {
                load_errors[index] = "[" + error.category() + "] " + error.what();
            } catch (const std::exception& error) {
                load_errors[index] = std::string("[error] ") + error.what();
            } catch (...) {
                std::lock_guard lock(exception_mutex);
                if (!worker_exception) worker_exception = std::current_exception();
                return;
            }
        }
    };

    const auto available_workers = std::max(1U, std::thread::hardware_concurrency());
    const auto worker_count = std::min<std::size_t>({requests.size(), 4U, available_workers});
    if (worker_count == 1) {
        worker();
    } else {
        std::vector<std::thread> workers;
        workers.reserve(worker_count);
        try {
            for (std::size_t i = 0; i < worker_count; ++i) workers.emplace_back(worker);
        } catch (...) {
            for (auto& thread : workers) if (thread.joinable()) thread.join();
            throw;
        }
        for (auto& thread : workers) thread.join();
    }
    if (worker_exception) std::rethrow_exception(worker_exception);
    if (cancellation.stop_requested()) throw std::runtime_error("static-prop model loading cancelled");
    std::size_t loaded_unique = 0;
    std::size_t failed_unique = 0;
    std::size_t reported_errors = 0;
    for (std::size_t i = 0; i < requests.size(); ++i) {
        if (loaded_models[i]) {
            ++loaded_unique;
            const auto& model = *loaded_models[i];
            if (requests[i].skin > 0 && static_cast<std::uint32_t>(requests[i].skin) >= model.skin_family_count)
                std::cerr << "[Models] " << requests[i].path << " requested skin " << requests[i].skin
                          << " outside " << model.skin_family_count << " families, using family 0\n";
            if (verbose) {
                std::size_t vertices = 0;
                for (const auto& mesh : model.meshes) vertices += mesh.vertices.size();
                std::cerr << "[Models] Geometry " << requests[i].path << " meshes=" << model.meshes.size()
                          << " vertices=" << vertices << " triangles=" << model.triangles << '\n';
            }
            if (verbose)
                std::cerr << "[Models] Loaded " << requests[i].path << " (skin " << requests[i].skin
                          << "): " << loaded_notes[i] << '\n';
        }
        if (load_errors[i].empty()) continue;
        ++failed_unique;
        if (verbose || reported_errors < 5) {
            std::cerr << "[Models] Failed " << requests[i].path << " (skin " << requests[i].skin
                      << "): " << load_errors[i] << '\n';
            ++reported_errors;
        }
    }
    if (failed_unique > reported_errors)
        std::cerr << "[Models] Additional unique failures suppressed (set LIBRESOURCE_DEBUG_MODELS=1 for all): "
                  << (failed_unique - reported_errors) << '\n';
    if (stats) {
        stats->unique_models_loaded = loaded_unique;
        stats->unique_models_failed = failed_unique;
    }
    std::cerr << "[Models] Successfully decoded unique models: " << loaded_unique << '\n'
              << "[Models] Failed unique models: " << failed_unique << '\n';

    std::vector<PlacedModel> placed_models;
    placed_models.reserve(static_props.size());
    for (const auto& prop : static_props) {
        if ((placed_models.size() & 0xFFU) == 0 && cancellation.stop_requested())
            throw std::runtime_error("static-prop placement cancelled");
        std::string normalized = prop.model_path;
        std::replace(normalized.begin(), normalized.end(), '\\', '/');
        const auto model_key = normalized + "#skin=" + std::to_string(prop.skin);
        const auto found = request_indices.find(model_key);
        if (found == request_indices.end() || !loaded_models[found->second]) continue;
        placed_models.push_back({std::filesystem::path(normalized).stem().string(),
                                 prop.origin, prop.angles, loaded_models[found->second], prop.lighting});
    }
    if (stats) {
        stats->placed_instances = placed_models.size();
        stats->skipped_instances = static_props.size() - placed_models.size();
    }
    std::cerr << "[Models] Placed instances: " << placed_models.size() << '\n'
              << "[Models] Skipped instances: " << (static_props.size() - placed_models.size()) << '\n';
    return placed_models;
}

namespace {
std::array<float, 3> lighting_position(const PlacedModel& prop) {
    if (prop.lighting.origin) return *prop.lighting.origin;
    // Model pivots are frequently at the base of a prop, inside the floor.
    std::array<float, 3> low{}, high{};
    low.fill(std::numeric_limits<float>::infinity());
    high.fill(-std::numeric_limits<float>::infinity());
    for (const auto& mesh : prop.model->meshes) {
        if (mesh.indices.empty()) continue;
        for (const auto& vertex : mesh.vertices) {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                low[axis] = std::min(low[axis], vertex.position[axis]);
                high[axis] = std::max(high[axis], vertex.position[axis]);
            }
        }
    }
    if (!std::isfinite(low[0])) return prop.origin;
    std::array<float, 3> center{};
    for (std::size_t axis = 0; axis < 3; ++axis)
        center[axis] = low[axis] * 0.5F + high[axis] * 0.5F;
    center = rotate(center, prop.angles);
    for (std::size_t axis = 0; axis < 3; ++axis) center[axis] += prop.origin[axis];
    return center;
}
} // namespace

void append_placed_models(bsp::TriangleMesh& world, const std::vector<PlacedModel>& props,
                          const bsp::Map* lighting_map) {
    std::optional<bsp::LeafAmbientLighting> lighting;
    if (lighting_map && !props.empty()) {
        try {
            lighting.emplace(*lighting_map);
        } catch (const std::runtime_error& error) {
            std::cerr << "[PropLighting] Ambient data unavailable: " << error.what() << '\n';
        }
    }
    std::size_t lit = 0, fallback = 0;
    std::map<std::string, std::uint32_t> material_indices;
    for (std::uint32_t i = 0; i < world.materials.size(); ++i) {
        const auto& material = world.materials[i];
        const auto key = material.vmt_path.empty() ? "name:" + material.name : "vmt:" + material.vmt_path;
        material_indices.emplace(key, i);
    }
    for (const auto& prop : props) {
        if (!prop.model) continue;
        std::optional<bsp::AmbientCube> cube;
        if (lighting) cube = lighting->sample(lighting_position(prop), prop.lighting.fallback_leaf);
        if (cube) ++lit;
        else ++fallback;
        for (const auto& mesh : prop.model->meshes) {
            if (mesh.indices.empty()) continue;
            const auto max_index = static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max());
            if (mesh.vertices.size() > max_index || mesh.indices.size() > max_index ||
                world.vertices.size() > max_index - mesh.vertices.size() ||
                world.indices.size() > max_index - mesh.indices.size())
                throw std::runtime_error("combined BSP/static-prop scene exceeds 32-bit mesh limits");
            const auto vertex_base = static_cast<std::uint32_t>(world.vertices.size());
            const auto first_index = static_cast<std::uint32_t>(world.indices.size());
            for (const auto& vertex : mesh.vertices) {
                const auto position = rotate(vertex.position, prop.angles);
                bsp::MeshVertex combined;
                combined.position = {position[0] + prop.origin[0], position[1] + prop.origin[1], position[2] + prop.origin[2]};
                combined.uv = vertex.uv;
                if (cube) combined.light = cube->evaluate(rotate(vertex.normal, prop.angles));
                world.vertices.push_back(combined);
            }
            for (const auto index : mesh.indices) {
                if (index >= mesh.vertices.size()) throw std::runtime_error("model mesh index exceeds its vertex buffer");
                world.indices.push_back(vertex_base + index);
            }
            const auto key = mesh.material_vmt_path.empty() ? "name:" + mesh.material_name : "vmt:" + mesh.material_vmt_path;
            auto found = material_indices.find(key);
            if (found == material_indices.end()) {
                const auto next = static_cast<std::uint32_t>(world.materials.size());
                world.materials.push_back({mesh.material_name.empty() ? "model_material" : mesh.material_name, mesh.material_vmt_path});
                found = material_indices.emplace(key, next).first;
            }
            const auto index_count = static_cast<std::uint32_t>(mesh.indices.size());
            world.faces.push_back({first_index, index_count, -1, found->second});
            const auto triangles = index_count / 3;
            if (triangles > std::numeric_limits<std::uint32_t>::max() - world.stats.triangles ||
                world.stats.rendered_faces == std::numeric_limits<std::uint32_t>::max() ||
                world.stats.source_faces == std::numeric_limits<std::uint32_t>::max())
                throw std::runtime_error("combined BSP/static-prop scene statistics overflow");
            world.stats.triangles += triangles;
            ++world.stats.rendered_faces;
            ++world.stats.source_faces;
        }
    }
    if (lighting_map)
        std::cerr << "[PropLighting] ambient=" << lit << " fallback=" << fallback << '\n';
}

void write_scene_obj(const bsp::TriangleMesh& world, const std::vector<PlacedModel>& props,
                     const std::filesystem::path& output_path,
                     const std::unordered_map<std::string, std::string>& diffuse_texture_files) {
    const auto material_path = output_path.parent_path() / (output_path.stem().string() + ".mtl");
    std::ofstream mtl(material_path);
    if (!mtl) throw std::runtime_error("cannot create material library: " + material_path.string());
    std::map<std::string, std::string> materials;
    for (std::size_t i = 0; i < world.materials.size(); ++i)
        materials.emplace(bsp_material_id(i, world.materials[i]), world.materials[i].vmt_path);
    for (const auto& prop : props) {
        if (!prop.model) continue;
        for (const auto& mesh : prop.model->meshes)
            if (!mesh.material_name.empty()) materials.emplace(model_material_id(mesh), mesh.material_vmt_path);
    }
    mtl.precision(9);
    for (const auto& [name, vmt_path] : materials) {
        mtl << "newmtl " << name << '\n' << "Kd 1 1 1\n" << "illum 2\n";
        if (!vmt_path.empty()) {
            mtl << "# Source VMT: " << vmt_path << '\n';
            const auto texture = diffuse_texture_files.find(vmt_path);
            if (texture != diffuse_texture_files.end()) mtl << "map_Kd " << texture->second << '\n';
        }
        mtl << '\n';
    }
    if (!mtl) throw std::runtime_error("failed writing material library: " + material_path.string());

    std::ofstream out(output_path);
    if (!out) throw std::runtime_error("cannot create OBJ file: " + output_path.string());
    out << "mtllib " << material_path.filename().string() << '\n';
    out.precision(9);
    std::uint64_t vertex_base = 1;
    std::uint64_t uv_base = 1;
    std::uint64_t normal_base = 1;

    out << "o world_bsp\n";
    for (const auto& vertex : world.vertices)
        out << "v " << vertex.position[0] << ' ' << vertex.position[1] << ' ' << vertex.position[2] << '\n';
    for (const auto& vertex : world.vertices) out << "vt " << vertex.uv[0] << ' ' << vertex.uv[1] << '\n';
    for (const auto& face : world.faces) {
        out << "g bsp_material_" << face.material_index << '\n';
        if (face.material_index < world.materials.size())
            out << "usemtl " << bsp_material_id(face.material_index, world.materials[face.material_index]) << '\n';
        const auto end = static_cast<std::size_t>(face.first_index) + face.index_count;
        for (std::size_t i = face.first_index; i + 2 < end; i += 3) {
            out << "f";
            for (std::size_t k = 0; k < 3; ++k) {
                const auto index = vertex_base + world.indices[i + k];
                out << ' ' << index << '/' << uv_base + world.indices[i + k];
            }
            out << '\n';
        }
    }
    vertex_base += world.vertices.size();
    uv_base += world.vertices.size();

    for (std::size_t prop_index = 0; prop_index < props.size(); ++prop_index) {
        const auto& prop = props[prop_index];
        if (!prop.model) continue;
        for (const auto& mesh : prop.model->meshes) {
            out << "o " << safe_name(prop.name) << '_' << prop_index << '_' << safe_name(mesh.name) << '\n';
            if (!mesh.material_name.empty()) out << "usemtl " << model_material_id(mesh) << '\n';
            for (const auto& vertex : mesh.vertices) {
                const auto position = rotate(vertex.position, prop.angles);
                out << "v " << position[0] + prop.origin[0] << ' '
                    << position[1] + prop.origin[1] << ' ' << position[2] + prop.origin[2] << '\n';
            }
            for (const auto& vertex : mesh.vertices) out << "vt " << vertex.uv[0] << ' ' << vertex.uv[1] << '\n';
            for (const auto& vertex : mesh.vertices) {
                auto normal = rotate(vertex.normal, prop.angles);
                const auto length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
                if (length > 0.0F) for (auto& component : normal) component /= length;
                out << "vn " << normal[0] << ' ' << normal[1] << ' ' << normal[2] << '\n';
            }
            for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
                out << "f";
                for (std::size_t k = 0; k < 3; ++k) {
                    const auto index = static_cast<std::uint64_t>(mesh.indices[i + k]);
                    out << ' ' << vertex_base + index << '/' << uv_base + index << '/' << normal_base + index;
                }
                out << '\n';
            }
            vertex_base += mesh.vertices.size();
            uv_base += mesh.vertices.size();
            normal_base += mesh.vertices.size();
        }
    }
    if (!out) throw std::runtime_error("failed while writing OBJ file: " + output_path.string());
}

static SceneMaterialTextures load_scene_materials(
    const bsp::TriangleMesh& scene, filesystem::GameFileSystem& game_files,
    const SceneMaterialProgress& progress, bool realtime) {
    SceneMaterialTextures result;
    auto& images = result.base;
    images.reserve(scene.materials.size());
    result.secondary.reserve(scene.materials.size());
    result.alpha_test.reserve(scene.materials.size());
    result.alpha_test_reference.reserve(scene.materials.size());
    result.translucent.reserve(scene.materials.size());
    std::size_t textured_count = 0;
    std::size_t untextured_count = 0;
    std::size_t decode_fallback_count = 0;
    std::size_t secondary_texture_count = 0;
    std::size_t alpha_test_count = 0;
    std::size_t translucent_count = 0;
    std::vector<std::size_t> face_counts(scene.materials.size(), 0);
    std::vector<std::size_t> triangle_counts(scene.materials.size(), 0);
    for (const auto& face : scene.faces) {
        if (face.material_index >= scene.materials.size()) continue;
        ++face_counts[face.material_index];
        triangle_counts[face.material_index] += face.index_count / 3;
    }
    struct LoadedMaterial {
        texture::RgbaTexture base{1, 1, 0, {255, 255, 255, 255}};
        std::optional<texture::RgbaTexture> secondary;
        MaterialRenderSettings settings;
        bool textured{};
        bool untextured{};
        bool decode_fallback{};
        std::string detail;
        std::optional<std::pair<std::size_t, std::string>> textured_detail;
        std::vector<std::string> warnings;
    };
    std::vector<LoadedMaterial> loaded(scene.materials.size());
    VmtDocumentCache vmt_cache;
    VtfTextureCache texture_cache;
    constexpr std::uint32_t preview_texture_max_dimension = 1024;

    if (realtime && !scene.sky.positions.empty()) {
        std::cerr << "[Sky] name=" << scene.sky.name << " faces=" << scene.sky.face_count
                  << " triangles=" << scene.sky.positions.size() / 3 << '\n';
        try {
            result.sky = load_sky(scene.sky.name, game_files, vmt_cache, texture_cache, preview_texture_max_dimension);
            std::cerr << "[Sky] Loaded 6 LDR faces, cube side=" << result.sky->size << '\n';
        } catch (const std::runtime_error& error) {
            std::cerr << "[Sky] Disabled, retaining clear background: " << error.what() << '\n';
        }
    }

    const auto load_material = [&](std::size_t material_index) {
        const auto& material_slot = scene.materials[material_index];
        auto& output = loaded[material_index];
        const auto usage = " [" + std::to_string(face_counts[material_index]) + " faces, " +
            std::to_string(triangle_counts[material_index]) + " triangles]";
        if (!material_slot.vmt_path.empty()) {
            try { output.settings = load_vmt_render_settings(game_files, vmt_cache, material_slot.vmt_path, realtime); }
            catch (const std::exception& error) {
                output.warnings.push_back(material_slot.name + " alpha-test settings: " + error.what() +
                                          " (using opaque fallback)");
            }
        }
        if (output.settings.water != WaterSide::none) {
            const auto property = [&](const char* key) {
                std::unordered_set<std::string> visited;
                return find_vmt_scalar_property(game_files, vmt_cache, material_slot.vmt_path, key, visited, 0);
            };
            // The BSP already supplies opposite-winding faces with their own material.
            // Do not generate more geometry from $bottommaterial.
            auto tint = water_color(property("$fogcolor").value_or(""));
            if (!tint) tint = water_color(property("$refracttint").value_or(""));
            if (!tint) output.warnings.push_back(material_slot.name + ": missing or invalid water tint, using default");
            const auto rgb = tint.value_or(std::array<std::uint8_t, 3>{45, 76, 83});
            float opacity = 0.62F;
            if (const auto alpha = property("$alpha")) {
                std::istringstream in(*alpha);
                float parsed{};
                if (in >> parsed && (in >> std::ws).eof() && std::isfinite(parsed) && parsed >= 0 && parsed <= 1)
                    opacity = parsed;
                else output.warnings.push_back(material_slot.name + ": invalid water opacity, using default");
            }
            output.base = {1, 1, 0, {rgb[0], rgb[1], rgb[2],
                                    static_cast<std::uint8_t>(std::lround(opacity * 255.0F))}};
            if (const auto normal = property("$normalmap")) {
                try {
                    output.secondary = load_vtf_texture_path(game_files, texture_cache, *normal,
                                                             nullptr, nullptr, preview_texture_max_dimension);
                } catch (const std::runtime_error& error) {
                    output.warnings.push_back(material_slot.name + ": " + error.what() + " (flat water)");
                }
            }
            return;
        }
        if (material_slot.vmt_path.empty()) {
            output.untextured = true;
            output.detail = material_slot.name + " (no VMT path)" + usage;
            return;
        }
        try {
            std::string no_texture_reason;
            std::string resolved_vtf_path;
            auto image = load_vmt_base_texture(game_files, vmt_cache, texture_cache, material_slot.vmt_path,
                                               &no_texture_reason, &resolved_vtf_path,
                                               preview_texture_max_dimension, texture::MipSelection::chain);
            if (!image) {
                output.untextured = true;
                output.detail = material_slot.name + " (" + no_texture_reason + ")" + usage;
                return;
            }
            output.base = std::move(*image);
            output.textured = true;
            std::string resolved_secondary_path;
            try {
                output.secondary = load_vmt_base_texture2(game_files, vmt_cache, texture_cache,
                    material_slot.vmt_path, &resolved_secondary_path, preview_texture_max_dimension);
            } catch (const std::exception& error) {
                output.warnings.push_back(material_slot.name + " secondary texture: " + error.what() +
                                          " (using base texture for both layers)");
            }
            if (triangle_counts[material_index] != 0) {
                const auto alpha_test_description = output.settings.alpha_test
                    ? " [alpha test, reference " + std::to_string(output.settings.alpha_test_reference) + "]" : std::string{};
                const auto translucent_description = output.settings.translucent ? " [translucent]" : std::string{};
                output.textured_detail.emplace(triangle_counts[material_index], material_slot.name +
                    " -> " + resolved_vtf_path +
                    (output.secondary ? " + " + resolved_secondary_path : std::string{}) +
                    alpha_test_description + translucent_description + usage);
            }
        } catch (const std::exception& error) {
            output.base = texture::RgbaTexture{1, 1, 0, {255, 0, 255, 255}};
            output.decode_fallback = true;
            output.warnings.push_back(material_slot.name + ": " + error.what() + " (using magenta fallback)");
        }
    };

    if (progress) progress(0, scene.materials.size());
    std::atomic<std::size_t> next_material{};
    std::atomic<bool> failed{};
    std::mutex progress_mutex;
    std::size_t completed_materials{};
    std::mutex exception_mutex;
    std::exception_ptr worker_exception;
    const auto worker = [&] {
        while (!failed.load(std::memory_order_relaxed)) {
            const auto index = next_material.fetch_add(1, std::memory_order_relaxed);
            if (index >= scene.materials.size()) return;
            try {
                load_material(index);
                if (progress) {
                    std::lock_guard lock(progress_mutex);
                    progress(++completed_materials, scene.materials.size());
                }
            } catch (...) {
                failed.store(true, std::memory_order_relaxed);
                std::lock_guard lock(exception_mutex);
                if (!worker_exception) worker_exception = std::current_exception();
            }
        }
    };
    const auto available_workers = std::max(1U, std::thread::hardware_concurrency());
    const auto worker_count = std::min<std::size_t>({scene.materials.size(), 4U, available_workers});
    std::vector<std::thread> workers;
    workers.reserve(worker_count);
    try {
        for (std::size_t i = 0; i < worker_count; ++i) workers.emplace_back(worker);
    } catch (...) {
        failed.store(true, std::memory_order_relaxed);
        for (auto& thread : workers) if (thread.joinable()) thread.join();
        throw;
    }
    for (auto& thread : workers) thread.join();
    if (worker_exception) std::rethrow_exception(worker_exception);

    std::size_t above_count{}, below_count{}, water_normals{}, water_faces{}, water_triangles{};
    std::vector<std::string> untextured_details;
    std::vector<std::pair<std::size_t, std::string>> textured_details;
    for (std::size_t i = 0; i < loaded.size(); ++i) {
        auto& material = loaded[i];
        result.alpha_test.push_back(material.settings.alpha_test);
        result.alpha_test_reference.push_back(material.settings.alpha_test_reference);
        result.translucent.push_back(material.settings.translucent);
        result.lighting.push_back(material.settings.lighting);
        if (material.settings.alpha_test) ++alpha_test_count;
        if (material.settings.translucent) ++translucent_count;
        if (material.textured) ++textured_count;
        if (material.untextured) {
            ++untextured_count;
            untextured_details.push_back(std::move(material.detail));
        }
        if (material.decode_fallback) ++decode_fallback_count;
        result.water.push_back(material.settings.water);
        if (material.settings.water != WaterSide::none) {
            if (material.settings.water == WaterSide::above) ++above_count;
            else ++below_count;
            if (material.secondary) ++water_normals;
            water_faces += face_counts[i];
            water_triangles += triangle_counts[i];
        } else if (material.secondary) ++secondary_texture_count;
        if (material.textured_detail) textured_details.push_back(std::move(*material.textured_detail));
        for (const auto& warning : material.warnings)
            std::cerr << "[ModelMaterials] warning: " << warning << '\n';
        images.push_back(std::move(material.base));
        result.secondary.push_back(std::move(material.secondary));
    }
    if (progress) progress(scene.materials.size(), scene.materials.size());
    if (above_count + below_count)
        std::cerr << "[Water] above=" << above_count << " below=" << below_count
                  << " normal_maps=" << water_normals << " faces=" << water_faces
                  << " triangles=" << water_triangles << '\n';
    std::cerr << "[ModelMaterials] decoded " << textured_count << '/' << scene.materials.size()
              << " VMT diffuse textures (material slots, not surface coverage); " << untextured_count << " materials have none"
              << " (white diffuse fallback), " << decode_fallback_count
              << " used magenta fallback; " << secondary_texture_count
              << " materials have $basetexture2 for vertex blending; " << alpha_test_count
              << " materials enable alpha-test cutouts; " << translucent_count
              << " materials are translucent\n";
    std::stable_sort(textured_details.begin(), textured_details.end(),
                     [](const auto& lhs, const auto& rhs) { return lhs.first > rhs.first; });
    constexpr std::size_t max_texture_details = 12;
    for (std::size_t i = 0; i < std::min(textured_details.size(), max_texture_details); ++i)
        std::cerr << "[ModelMaterials] textured material: " << textured_details[i].second << '\n';
    constexpr std::size_t max_untextured_details = 12;
    for (std::size_t i = 0; i < std::min(untextured_details.size(), max_untextured_details); ++i)
        std::cerr << "[ModelMaterials] untextured material: " << untextured_details[i] << '\n';
    if (untextured_details.size() > max_untextured_details)
        std::cerr << "[ModelMaterials] ... and " << untextured_details.size() - max_untextured_details
                  << " more untextured materials\n";
    return result;
}

SceneMaterialTextures load_scene_material_texture_sets(
    const bsp::TriangleMesh& scene, filesystem::GameFileSystem& game_files,
    const SceneMaterialProgress& progress) {
    return load_scene_materials(scene, game_files, progress, true);
}

SceneMaterialTextures load_offscreen_materials(
    const bsp::TriangleMesh& scene, filesystem::GameFileSystem& game_files) {
    return load_scene_materials(scene, game_files, {}, false);
}

std::vector<texture::RgbaTexture> load_scene_material_textures(
    const bsp::TriangleMesh& scene, filesystem::GameFileSystem& game_files) {
    // A water tint is a shader parameter, not a diffuse map.
    auto textures = load_offscreen_materials(scene, game_files);
    return std::move(textures.base);
}

std::size_t export_textured_scene_obj(const bsp::TriangleMesh& world, const std::vector<PlacedModel>& props,
                                      filesystem::GameFileSystem& game_files,
                                      const std::filesystem::path& output_path) {
    std::set<std::string> material_paths;
    for (const auto& material : world.materials)
        if (!material.vmt_path.empty()) material_paths.insert(material.vmt_path);
    for (const auto& prop : props) {
        if (!prop.model) continue;
        for (const auto& mesh : prop.model->meshes)
            if (!mesh.material_vmt_path.empty()) material_paths.insert(mesh.material_vmt_path);
    }

    const auto texture_directory = output_path.parent_path() / (output_path.stem().string() + "_textures");
    std::unordered_map<std::string, std::string> diffuse_texture_files;
    std::size_t texture_index = 0;
    VmtDocumentCache vmt_cache;
    VtfTextureCache texture_cache;
    for (const auto& vmt_path : material_paths) {
        try {
            const auto image = load_vmt_base_texture(game_files, vmt_cache, texture_cache, vmt_path);
            if (!image) continue;
            std::filesystem::create_directories(texture_directory);
            const auto filename = "texture_" + std::to_string(texture_index++) + ".ppm";
            write_texture_ppm(texture_directory / filename, *image);
            diffuse_texture_files.emplace(vmt_path,
                (texture_directory.filename() / filename).generic_string());
        } catch (const std::exception& error) {
            std::cerr << "warning: no diffuse texture for " << vmt_path << ": " << error.what() << '\n';
        }
    }
    write_scene_obj(world, props, output_path, diffuse_texture_files);
    return diffuse_texture_files.size();
}

} // namespace libresource::model
