#pragma once

#include <span>
#include <string>
#include <vector>

namespace libresource::audio {

enum class MenuCue { navigate, confirm, back };

// Small cross-platform audio output used by the launch menu. Source WAV clips
// are decoded by miniaudio; synthesized cues are used when no game clip exists.
class MenuAudio {
public:
    MenuAudio() noexcept;
    ~MenuAudio();
    MenuAudio(const MenuAudio&) = delete;
    MenuAudio& operator=(const MenuAudio&) = delete;

    [[nodiscard]] bool output_available() const noexcept;
    [[nodiscard]] const std::string& output_error() const noexcept;
    [[nodiscard]] bool play_wave(std::span<const unsigned char> encoded_wave) noexcept;
    void play_cue(MenuCue cue) noexcept;

private:
    struct State;
    State* state_{};
};

} // namespace libresource::audio
