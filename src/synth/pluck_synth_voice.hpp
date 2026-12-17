#pragma once

#include "audio/dsp_interfaces.hpp"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace synaps::synth {

class PluckSynthVoice final : public synaps::audio::IVoice {
public:
    std::string id() const override { return "pluck_synth_voice"; }
    void prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) override;
    void reset(uint64_t seed) override;
    void render_interleaved(std::vector<float>& out_interleaved, int num_frames) override;

private:
    synaps::audio::RenderContext ctx_{};
    uint64_t seed_ = 1;
    double freq_hz_ = 196.0;
    double duration_sec_ = 0.85;
    double gain_ = 0.72;
    double damping_ = 0.45;

    std::vector<double> delay_line_;
    size_t write_idx_ = 0;
    double prev_sample_ = 0.0;
    int rendered_frames_ = 0;
};

} // namespace synaps::synth
