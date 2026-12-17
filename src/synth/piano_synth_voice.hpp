#pragma once

#include "audio/dsp_interfaces.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace synaps::synth {

class PianoSynthVoice final : public synaps::audio::IVoice {
public:
    std::string id() const override { return "piano_synth_voice"; }
    void prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) override;
    void reset(uint64_t seed) override;
    void render_interleaved(std::vector<float>& out_interleaved, int num_frames) override;

private:
    synaps::audio::RenderContext ctx_{};
    uint64_t seed_ = 1;
    double freq_hz_ = 261.625565;
    double duration_sec_ = 0.9;
    double gain_ = 0.75;
    double brightness_ = 0.7;

    std::array<double, 4> phases_{0.0, 0.0, 0.0, 0.0};
    int rendered_frames_ = 0;
};

} // namespace synaps::synth
