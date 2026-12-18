#include "libresource/audio/menu_audio.hpp"

#include "miniaudio.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace libresource::audio {
struct MenuAudio::State {
    static void audio_callback(ma_device* device, void* output, const void* input, ma_uint32 frame_count);
    ma_device device{};
    bool device_initialized{};
    bool device_started{};
    std::string error;
    std::shared_ptr<const std::vector<float>> clip;
    std::atomic<std::size_t> cursor{};
};

namespace {
constexpr ma_uint32 output_rate = 48000;
constexpr std::size_t maximum_clip_frames = static_cast<std::size_t>(output_rate) * 8;
}

void MenuAudio::State::audio_callback(ma_device* device, void* output, const void*, ma_uint32 frame_count) {
    auto* state = static_cast<State*>(device->pUserData);
    auto* samples = static_cast<float*>(output);
    std::fill_n(samples, static_cast<std::size_t>(frame_count) * 2, 0.0F);
    const auto clip = std::atomic_load_explicit(&state->clip, std::memory_order_acquire);
    if (!clip || clip->empty()) return;
    const auto cursor = state->cursor.load(std::memory_order_relaxed);
    const auto available = clip->size() > cursor ? clip->size() - cursor : 0;
    const auto count = std::min(static_cast<std::size_t>(frame_count), available / 2);
    std::copy_n(clip->data() + cursor, count * 2, samples);
    state->cursor.store(cursor + count * 2, std::memory_order_relaxed);
}

namespace {

std::vector<float> make_tone(libresource::audio::MenuCue cue) {
    double base_frequency = 620.0;
    std::size_t frame_count = 3000;
    switch (cue) {
    case MenuCue::navigate: base_frequency = 620.0; frame_count = 2600; break;
    case MenuCue::confirm: base_frequency = 840.0; frame_count = 5200; break;
    case MenuCue::back: base_frequency = 410.0; frame_count = 4000; break;
    }
    std::vector<float> samples(frame_count * 2);
    constexpr double pi = 3.14159265358979323846;
    for (std::size_t frame = 0; frame < frame_count; ++frame) {
        const double t = static_cast<double>(frame) / output_rate;
        const double progress = static_cast<double>(frame) / static_cast<double>(frame_count);
        const double frequency = base_frequency * (1.0 - 0.12 * progress);
        const double attack = std::min(1.0, static_cast<double>(frame) / 180.0);
        const double release = std::min(1.0, static_cast<double>(frame_count - frame) / 850.0);
        const float value = static_cast<float>(0.13 * attack * release * std::sin(2.0 * pi * frequency * t));
        samples[frame * 2] = value;
        samples[frame * 2 + 1] = value;
    }
    return samples;
}
} // namespace

MenuAudio::MenuAudio() noexcept {
    try {
        state_ = new State;
        auto config = ma_device_config_init(ma_device_type_playback);
        config.playback.format = ma_format_f32;
        config.playback.channels = 2;
        config.sampleRate = output_rate;
        config.dataCallback = State::audio_callback;
        config.pUserData = state_;
        const auto init_result = ma_device_init(nullptr, &config, &state_->device);
        if (init_result != MA_SUCCESS) {
            state_->error = std::string("audio output unavailable: ") + ma_result_description(init_result);
            return;
        }
        state_->device_initialized = true;
        const auto start_result = ma_device_start(&state_->device);
        if (start_result != MA_SUCCESS) {
            state_->error = std::string("cannot start audio output: ") + ma_result_description(start_result);
            return;
        }
        state_->device_started = true;
    } catch (...) {
        if (state_) state_->error = "audio output initialization failed";
    }
}

MenuAudio::~MenuAudio() {
    if (!state_) return;
    if (state_->device_started) ma_device_stop(&state_->device);
    if (state_->device_initialized) ma_device_uninit(&state_->device);
    delete state_;
}

bool MenuAudio::output_available() const noexcept {
    return state_ && state_->device_started;
}

const std::string& MenuAudio::output_error() const noexcept {
    static const std::string no_state_error = "audio output initialization failed";
    return state_ ? state_->error : no_state_error;
}

bool MenuAudio::play_wave(std::span<const unsigned char> encoded_wave) noexcept {
    if (!output_available() || encoded_wave.empty()) return false;
    ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 2, output_rate);
    ma_decoder decoder{};
    if (ma_decoder_init_memory(encoded_wave.data(), encoded_wave.size(), &config, &decoder) != MA_SUCCESS)
        return false;
    std::vector<float> decoded;
    std::array<float, 2048 * 2> block{};
    try {
        decoded.reserve(8192);
        std::size_t total_frames = 0;
        while (total_frames < maximum_clip_frames) {
            const auto requested = static_cast<ma_uint64>(std::min<std::size_t>(2048, maximum_clip_frames - total_frames));
            ma_uint64 frames_read = 0;
            const auto result = ma_decoder_read_pcm_frames(&decoder, block.data(), requested, &frames_read);
            if (frames_read == 0) break;
            const auto samples_read = static_cast<std::size_t>(frames_read) * 2;
            decoded.insert(decoded.end(), block.begin(), block.begin() + static_cast<std::ptrdiff_t>(samples_read));
            total_frames += static_cast<std::size_t>(frames_read);
            if (result != MA_SUCCESS) break;
        }
    } catch (...) {
        ma_decoder_uninit(&decoder);
        return false;
    }
    ma_decoder_uninit(&decoder);
    if (decoded.empty()) return false;
    try {
        auto clip = std::make_shared<const std::vector<float>>(std::move(decoded));
        state_->cursor.store(0, std::memory_order_relaxed);
        std::atomic_store_explicit(&state_->clip, std::move(clip), std::memory_order_release);
        return true;
    } catch (...) {
        return false;
    }
}

void MenuAudio::play_cue(MenuCue cue) noexcept {
    if (!output_available()) return;
    try {
        auto clip = std::make_shared<const std::vector<float>>(make_tone(cue));
        state_->cursor.store(0, std::memory_order_relaxed);
        std::atomic_store_explicit(&state_->clip, std::move(clip), std::memory_order_release);
    } catch (...) {
    }
}

} // namespace libresource::audio
