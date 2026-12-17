#include "synth/bass_synth_voice.hpp"
#include "synth/voice_pitch.hpp"

#include <algorithm>
#include <cmath>

namespace synaps::synth {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

void BassSynthVoice::prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) {
    ctx_ = ctx;
    freq_hz_ = resolve_voice_freq_hz(params, 55.0);
    duration_sec_ = (params.is_object() && params.contains("duration_sec") && params["duration_sec"].is_number())
        ? std::max(0.02, params["duration_sec"].get<double>())
        : 0.6;
    gain_ = (params.is_object() && params.contains("gain") && params["gain"].is_number())
        ? std::clamp(params["gain"].get<double>(), 0.0, 2.0)
        : 0.75;
    sub_mix_ = (params.is_object() && params.contains("sub_mix") && params["sub_mix"].is_number())
        ? std::clamp(params["sub_mix"].get<double>(), 0.0, 1.0)
        : 0.55;
    cutoff_hz_ = (params.is_object() && params.contains("cutoff_hz") && params["cutoff_hz"].is_number())
        ? std::clamp(params["cutoff_hz"].get<double>(), 40.0, 12000.0)
        : 900.0;
    env_amt_ = (params.is_object() && params.contains("env_amt") && params["env_amt"].is_number())
        ? std::clamp(params["env_amt"].get<double>(), 0.0, 8000.0)
        : 1600.0;
}

void BassSynthVoice::reset(uint64_t seed) {
    seed_ = seed;
    phase_main_ = static_cast<double>(seed_ % 1000) / 1000.0;
    phase_sub_ = phase_main_;
    lp_state_ = 0.0;
    rendered_frames_ = 0;
}

void BassSynthVoice::render_interleaved(std::vector<float>& out_interleaved, int num_frames) {
    const int ch = std::max(1, ctx_.channels);
    const double sr = std::max(8000.0, static_cast<double>(ctx_.sample_rate));
    const int total_frames = static_cast<int>(std::llround(duration_sec_ * sr));
    out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(ch), 0.0f);

    const double step_main = freq_hz_ / sr;
    const double step_sub = (freq_hz_ * 0.5) / sr;

    for (int i = 0; i < num_frames; ++i) {
        if (rendered_frames_ >= total_frames) {
            break;
        }
        const double t_norm = static_cast<double>(rendered_frames_) / static_cast<double>(std::max(1, total_frames));
        const double atk = std::min(1.0, static_cast<double>(rendered_frames_) / std::max(1.0, 0.008 * sr));
        const double rel = std::pow(1.0 - t_norm, 1.6);
        const double amp_env = atk * rel;
        const double filt_env = std::pow(1.0 - t_norm, 2.4);

        const double saw = 2.0 * phase_main_ - 1.0;
        const double sub = std::sin(2.0 * kPi * phase_sub_);
        const double raw_osc = (1.0 - sub_mix_) * saw + sub_mix_ * sub;

        const double fc = std::clamp(cutoff_hz_ + env_amt_ * filt_env, 35.0, sr * 0.45);
        const double alpha = 1.0 - std::exp(-2.0 * kPi * fc / sr);
        lp_state_ += alpha * (raw_osc - lp_state_);

        const float sample_val = static_cast<float>(std::tanh(lp_state_ * 1.4) * amp_env * gain_);
        for (int c = 0; c < ch; ++c) {
            out_interleaved[static_cast<size_t>(i) * static_cast<size_t>(ch) + static_cast<size_t>(c)] = sample_val;
        }

        phase_main_ += step_main;
        if (phase_main_ >= 1.0) phase_main_ -= 1.0;
        phase_sub_ += step_sub;
        if (phase_sub_ >= 1.0) phase_sub_ -= 1.0;
        ++rendered_frames_;
    }
}

} // namespace synaps::synth
