#pragma once

#include "audio/dsp_interfaces.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace synaps::synth {

class SupersawSynthVoice final : public synaps::audio::IVoice {
public:
    std::string id() const override { return "supersaw_synth_voice"; }
    void prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) override;
    void reset(uint64_t seed) override;
    void render_interleaved(std::vector<float>& out_interleaved, int num_frames) override;

private:
    synaps::audio::RenderContext ctx_{};
    uint64_t seed_ = 1;
    double freq_hz_ = 130.81278;
    double duration_sec_ = 1.0;
    double gain_ = 0.65;
    double detune_ = 0.25;
    double cutoff_hz_ = 2800.0;

    std::array<double, 5> phases_{0.0, 0.0, 0.0, 0.0, 0.0};
    double lp_state_ = 0.0;
    int rendered_frames_ = 0;
};

} // namespace synaps::synth
