#pragma once

#include "audio/dsp_interfaces.hpp"
#include "audio/zdf_oversample.hpp"

#include <random>
#include <string>
#include <vector>

namespace synaps::synth {

class SynapsDrumVoice final : public synaps::audio::IVoice {
public:
    std::string id() const override { return "synaps_drum_voice"; }

    void prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) override;
    void reset(uint64_t seed) override;
    void render_interleaved(std::vector<float>& out_interleaved, int num_frames) override;

private:
    int sample_rate_ = 48000;
    int channels_ = 2;
    int item_index_ = 0;

    double duration_sec_ = 0.40;
    double base_freq_hz_ = 52.0;
    double pitch_env_oct_ = 2.2;
    double pitch_decay_ms_ = 28.0;
    double amp_decay_ms_ = 260.0;

    double fm_ratio_ = 1.41421356;
    double fm_amount_ = 0.35;
    double fm_decay_ms_ = 35.0;

    double noise_mix_ = 0.18;
    double noise_decay_ms_ = 14.0;
    double noise_hp_hz_ = 1800.0;

    double filter_cutoff_hz_ = 2400.0;
    double filter_q_ = 0.85;
    double drive_ = 1.4;
    double gain_ = 0.80;
    double humanize_pct_ = 4.0;

    double h_pitch_decay_ = 1.0;
    double h_amp_decay_ = 1.0;
    double h_cutoff_ = 1.0;
    double h_fm_ = 1.0;

    double carrier_phase_ = 0.0;
    double mod_phase_ = 0.0;
    double hp_state_l_ = 0.0;
    double hp_state_r_ = 0.0;
    double prev_noise_l_ = 0.0;
    double prev_noise_r_ = 0.0;
    int frame_pos_ = 0;

    uint64_t seed_ = 1;
    std::mt19937_64 rng_;
    std::vector<synaps::audio::ZdfSvfChannel> filters_;
};

} // namespace synaps::synth
