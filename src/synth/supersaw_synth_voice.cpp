#include "synth/supersaw_synth_voice.hpp"
#include "synth/voice_pitch.hpp"

#include <algorithm>
#include <cmath>

namespace synaps::synth {

namespace {
constexpr double kPi = 3.14159265358979323846;

inline double poly_blep(double t, double dt) {
    if (dt <= 0.0) return 0.0;
    if (t < dt) {
        double x = t / dt;
        return x + x - x * x - 1.0;
    }
    if (t > 1.0 - dt) {
        double x = (t - 1.0) / dt;
        return x * x + x + x + 1.0;
    }
    return 0.0;
}
}

void SupersawSynthVoice::prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) {
    ctx_ = ctx;
    freq_hz_ = resolve_voice_freq_hz(params, 130.81278);
    duration_sec_ = (params.is_object() && params.contains("duration_sec") && params["duration_sec"].is_number())
        ? std::max(0.05, params["duration_sec"].get<double>())
        : 1.0;
    gain_ = (params.is_object() && params.contains("gain") && params["gain"].is_number())
        ? std::clamp(params["gain"].get<double>(), 0.0, 2.0)
        : 0.65;
    detune_ = (params.is_object() && params.contains("detune") && params["detune"].is_number())
        ? std::clamp(params["detune"].get<double>(), 0.0, 1.0)
        : 0.25;
    cutoff_hz_ = (params.is_object() && params.contains("cutoff_hz") && params["cutoff_hz"].is_number())
        ? std::clamp(params["cutoff_hz"].get<double>(), 80.0, 14000.0)
        : 2800.0;
}

void SupersawSynthVoice::reset(uint64_t seed) {
    seed_ = seed;
    for (size_t k = 0; k < phases_.size(); ++k) {
        phases_[k] = static_cast<double>((seed_ * 47 + k * 211) % 1000) / 1000.0;
    }
    lp_state_ = 0.0;
    rendered_frames_ = 0;
}

void SupersawSynthVoice::render_interleaved(std::vector<float>& out_interleaved, int num_frames) {
    const int ch = std::max(1, ctx_.channels);
    const double sr = std::max(8000.0, static_cast<double>(ctx_.sample_rate));
    const int total_frames = static_cast<int>(std::llround(duration_sec_ * sr));
    out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(ch), 0.0f);

    const double spread_semi = detune_ * 0.45;
    const double offsets[5] = {-2.0 * spread_semi, -spread_semi, 0.0, spread_semi, 2.0 * spread_semi};
    const double weights[5] = {0.16, 0.20, 0.28, 0.20, 0.16};

    const int atk_frames = std::max(1, static_cast<int>(std::llround(0.015 * sr)));
    const int rel_frames = std::max(1, static_cast<int>(std::llround(0.08 * sr)));
    const double alpha = 1.0 - std::exp(-2.0 * kPi * std::min(cutoff_hz_, sr * 0.45) / sr);

    for (int i = 0; i < num_frames; ++i) {
        if (rendered_frames_ >= total_frames) break;

        const double atk = std::min(1.0, static_cast<double>(rendered_frames_) / static_cast<double>(atk_frames));
        const int rem = total_frames - rendered_frames_;
        const double rel = (rem < rel_frames) ? (static_cast<double>(rem) / static_cast<double>(rel_frames)) : 1.0;
        const double env = atk * rel;

        double mix = 0.0;
        for (size_t k = 0; k < 5; ++k) {
            const double f_k = freq_hz_ * std::pow(2.0, offsets[k] / 12.0);
            const double dt = f_k / sr;
            double saw = 2.0 * phases_[k] - 1.0 - poly_blep(phases_[k], dt);
            mix += weights[k] * saw;
            phases_[k] += dt;
            if (phases_[k] >= 1.0) phases_[k] -= 1.0;
        }

        lp_state_ += alpha * (mix - lp_state_);
        const float sample_val = static_cast<float>(std::tanh(lp_state_ * 1.25) * env * gain_);
        for (int c = 0; c < ch; ++c) {
            out_interleaved[static_cast<size_t>(i) * static_cast<size_t>(ch) + static_cast<size_t>(c)] = sample_val;
        }
        ++rendered_frames_;
    }
}

} // namespace synaps::synth
