#include "synth/sub_drone_voice.hpp"
#include "synth/voice_pitch.hpp"

#include <algorithm>
#include <cmath>

namespace synaps::synth {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

void SubDroneVoice::prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) {
    ctx_ = ctx;
    freq_hz_ = resolve_voice_freq_hz(params, 55.0);
    duration_sec_ = (params.is_object() && params.contains("duration_sec") && params["duration_sec"].is_number())
        ? std::max(0.05, params["duration_sec"].get<double>())
        : 1.6;
    gain_ = (params.is_object() && params.contains("gain") && params["gain"].is_number())
        ? std::clamp(params["gain"].get<double>(), 0.0, 2.0)
        : 0.72;
    pulse_hz_ = (params.is_object() && params.contains("pulse_hz") && params["pulse_hz"].is_number())
        ? std::clamp(params["pulse_hz"].get<double>(), 0.05, 8.0)
        : 0.45;
}

void SubDroneVoice::reset(uint64_t seed) {
    seed_ = seed;
    phase_sub_ = static_cast<double>((seed_ * 7) % 1000) / 1000.0;
    phase_fifth_ = static_cast<double>((seed_ * 19) % 1000) / 1000.0;
    lfo_phase_ = 0.0;
    rendered_frames_ = 0;
}

void SubDroneVoice::render_interleaved(std::vector<float>& out_interleaved, int num_frames) {
    const int ch = std::max(1, ctx_.channels);
    const double sr = std::max(8000.0, static_cast<double>(ctx_.sample_rate));
    const int total_frames = static_cast<int>(std::llround(duration_sec_ * sr));
    out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(ch), 0.0f);

    const int atk_frames = std::max(1, static_cast<int>(std::llround(0.08 * sr)));
    const int rel_frames = std::max(1, static_cast<int>(std::llround(0.20 * sr)));

    for (int i = 0; i < num_frames; ++i) {
        if (rendered_frames_ >= total_frames) break;

        const double atk = std::min(1.0, static_cast<double>(rendered_frames_) / static_cast<double>(atk_frames));
        const int rem = total_frames - rendered_frames_;
        const double rel = (rem < rel_frames) ? (static_cast<double>(rem) / static_cast<double>(rel_frames)) : 1.0;
        const double lfo = 0.75 + 0.25 * std::sin(2.0 * kPi * lfo_phase_);
        const double env = atk * rel * lfo;

        const double sub = std::sin(2.0 * kPi * phase_sub_);
        const double fifth = std::sin(2.0 * kPi * phase_fifth_) * 0.22;
        const float sample_val = static_cast<float>(std::tanh((sub + fifth) * 1.15) * env * gain_);

        for (int c = 0; c < ch; ++c) {
            out_interleaved[static_cast<size_t>(i) * static_cast<size_t>(ch) + static_cast<size_t>(c)] = sample_val;
        }

        phase_sub_ += freq_hz_ / sr;
        if (phase_sub_ >= 1.0) phase_sub_ -= 1.0;
        phase_fifth_ += (freq_hz_ * 1.4983070768766815) / sr;
        if (phase_fifth_ >= 1.0) phase_fifth_ -= 1.0;
        lfo_phase_ += pulse_hz_ / sr;
        if (lfo_phase_ >= 1.0) lfo_phase_ -= 1.0;
        ++rendered_frames_;
    }
}

} // namespace synaps::synth
