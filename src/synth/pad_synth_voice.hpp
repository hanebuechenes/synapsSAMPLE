#pragma once

#include "audio/dsp_interfaces.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace synaps::synth {

class PadSynthVoice final : public synaps::audio::IVoice {
public:
    std::string id() const override { return "pad_synth_voice"; }
    void prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) override;
    void reset(uint64_t seed) override;
    void render_interleaved(std::vector<float>& out_interleaved, int num_frames) override;

private:
    synaps::audio::RenderContext ctx_{};
    uint64_t seed_ = 1;
    double freq_hz_ = 220.0;
    double duration_sec_ = 1.4;
    double gain_ = 0.65;
    double detune_cents_ = 12.0;

    std::array<double, 4> phases_{0.0, 0.0, 0.0, 0.0};
    double lp_state_ = 0.0;
    int rendered_frames_ = 0;
};

} // namespace synaps::synth
