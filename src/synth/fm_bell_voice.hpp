#pragma once

#include "audio/dsp_interfaces.hpp"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace synaps::synth {

class FmBellVoice final : public synaps::audio::IVoice {
public:
    std::string id() const override { return "fm_bell_voice"; }
    void prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) override;
    void reset(uint64_t seed) override;
    void render_interleaved(std::vector<float>& out_interleaved, int num_frames) override;

private:
    synaps::audio::RenderContext ctx_{};
    uint64_t seed_ = 1;
    double freq_hz_ = 440.0;
    double duration_sec_ = 1.1;
    double gain_ = 0.70;
    double ratio_ = 2.414;
    double fm_index_ = 4.5;

    double phase_c_ = 0.0;
    double phase_m_ = 0.0;
    int rendered_frames_ = 0;
};

} // namespace synaps::synth
