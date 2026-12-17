#pragma once

#include "audio/dsp_interfaces.hpp"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace synaps::synth {

class SubDroneVoice final : public synaps::audio::IVoice {
public:
    std::string id() const override { return "sub_drone_voice"; }
    void prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) override;
    void reset(uint64_t seed) override;
    void render_interleaved(std::vector<float>& out_interleaved, int num_frames) override;

private:
    synaps::audio::RenderContext ctx_{};
    uint64_t seed_ = 1;
    double freq_hz_ = 55.0;
    double duration_sec_ = 1.6;
    double gain_ = 0.72;
    double pulse_hz_ = 0.45;

    double phase_sub_ = 0.0;
    double phase_fifth_ = 0.0;
    double lfo_phase_ = 0.0;
    int rendered_frames_ = 0;
};

} // namespace synaps::synth
