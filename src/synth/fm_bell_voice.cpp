#include "synth/fm_bell_voice.hpp"
#include "synth/voice_pitch.hpp"

#include <algorithm>
#include <cmath>

namespace synaps::synth {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

void FmBellVoice::prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) {
    ctx_ = ctx;
    freq_hz_ = resolve_voice_freq_hz(params, 440.0);
    duration_sec_ = (params.is_object() && params.contains("duration_sec") && params["duration_sec"].is_number())
        ? std::max(0.05, params["duration_sec"].get<double>())
        : 1.1;
    gain_ = (params.is_object() && params.contains("gain") && params["gain"].is_number())
        ? std::clamp(params["gain"].get<double>(), 0.0, 2.0)
        : 0.70;
    ratio_ = (params.is_object() && params.contains("fm_ratio") && params["fm_ratio"].is_number())
        ? std::clamp(params["fm_ratio"].get<double>(), 0.25, 12.0)
        : 2.414;
    fm_index_ = (params.is_object() && params.contains("fm_index") && params["fm_index"].is_number())
        ? std::clamp(params["fm_index"].get<double>(), 0.0, 16.0)
        : 4.5;
}

void FmBellVoice::reset(uint64_t seed) {
    seed_ = seed;
    phase_c_ = static_cast<double>((seed_ * 13) % 1000) / 1000.0;
    phase_m_ = static_cast<double>((seed_ * 29) % 1000) / 1000.0;
    rendered_frames_ = 0;
}

void FmBellVoice::render_interleaved(std::vector<float>& out_interleaved, int num_frames) {
    const int ch = std::max(1, ctx_.channels);
    const double sr = std::max(8000.0, static_cast<double>(ctx_.sample_rate));
    const int total_frames = static_cast<int>(std::llround(duration_sec_ * sr));
    out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(ch), 0.0f);

    const int atk_frames = std::max(1, static_cast<int>(std::llround(0.003 * sr)));
    for (int i = 0; i < num_frames; ++i) {
        if (rendered_frames_ >= total_frames) break;

        const double t_sec = static_cast<double>(rendered_frames_) / sr;
        const double atk = std::min(1.0, static_cast<double>(rendered_frames_) / static_cast<double>(atk_frames));
        const double amp_env = atk * std::exp(-t_sec * (3.2 / std::max(0.15, duration_sec_)));
        const double idx_env = fm_index_ * std::exp(-t_sec * 6.5);

        const double mod = std::sin(2.0 * kPi * phase_m_) * idx_env;
        const double car = std::sin(2.0 * kPi * phase_c_ + mod);
        const float sample_val = static_cast<float>(std::tanh(car) * amp_env * gain_);

        for (int c = 0; c < ch; ++c) {
            out_interleaved[static_cast<size_t>(i) * static_cast<size_t>(ch) + static_cast<size_t>(c)] = sample_val;
        }

        phase_c_ += freq_hz_ / sr;
        if (phase_c_ >= 1.0) phase_c_ -= 1.0;
        phase_m_ += (freq_hz_ * ratio_) / sr;
        if (phase_m_ >= 1.0) phase_m_ -= 1.0;
        ++rendered_frames_;
    }
}

} // namespace synaps::synth
