#include "synth/pad_synth_voice.hpp"
#include "synth/voice_pitch.hpp"

#include <algorithm>
#include <cmath>

namespace synaps::synth {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

void PadSynthVoice::prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) {
    ctx_ = ctx;
    freq_hz_ = resolve_voice_freq_hz(params, 220.0);
    duration_sec_ = (params.is_object() && params.contains("duration_sec") && params["duration_sec"].is_number())
        ? std::max(0.05, params["duration_sec"].get<double>())
        : 1.4;
    gain_ = (params.is_object() && params.contains("gain") && params["gain"].is_number())
        ? std::clamp(params["gain"].get<double>(), 0.0, 2.0)
        : 0.65;
    detune_cents_ = (params.is_object() && params.contains("detune_cents") && params["detune_cents"].is_number())
        ? std::clamp(params["detune_cents"].get<double>(), 0.0, 60.0)
        : 12.0;
}

void PadSynthVoice::reset(uint64_t seed) {
    seed_ = seed;
    for (size_t k = 0; k < phases_.size(); ++k) {
        phases_[k] = static_cast<double>((seed_ * 31 + k * 197) % 1000) / 1000.0;
    }
    lp_state_ = 0.0;
    rendered_frames_ = 0;
}

void PadSynthVoice::render_interleaved(std::vector<float>& out_interleaved, int num_frames) {
    const int ch = std::max(1, ctx_.channels);
    const double sr = std::max(8000.0, static_cast<double>(ctx_.sample_rate));
    const int total_frames = static_cast<int>(std::llround(duration_sec_ * sr));
    out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(ch), 0.0f);

    // 4 Stimmen: Grundton (-detune), Quinte (+detune), Oktave, Dezime/None
    const double ratios[4] = {
        std::pow(2.0, -detune_cents_ / 1200.0),
        1.4983070768766815 * std::pow(2.0, detune_cents_ / 1200.0),
        2.0,
        2.996614153753363
    };
    const double weights[4] = {0.42, 0.24, 0.22, 0.12};

    const int atk_frames = std::max(1, static_cast<int>(std::llround(0.12 * sr)));
    const int rel_frames = std::max(1, static_cast<int>(std::llround(0.28 * sr)));
    const double alpha = 1.0 - std::exp(-2.0 * kPi * std::min(2200.0, sr * 0.35) / sr);

    for (int i = 0; i < num_frames; ++i) {
        if (rendered_frames_ >= total_frames) {
            break;
        }
        const double atk = std::min(1.0, static_cast<double>(rendered_frames_) / static_cast<double>(atk_frames));
        const int rem = total_frames - rendered_frames_;
        const double rel = (rem < rel_frames) ? (static_cast<double>(rem) / static_cast<double>(rel_frames)) : 1.0;
        const double env = atk * atk * rel;

        double mix = 0.0;
        for (size_t k = 0; k < 4; ++k) {
            const double lfo = 1.0 + 0.0012 * std::sin(2.0 * kPi * 0.35 * (static_cast<double>(rendered_frames_) / sr) + static_cast<double>(k));
            mix += weights[k] * std::sin(2.0 * kPi * phases_[k]);
            const double step = (freq_hz_ * ratios[k] * lfo) / sr;
            phases_[k] += step;
            if (phases_[k] >= 1.0) phases_[k] -= 1.0;
        }

        lp_state_ += alpha * (mix - lp_state_);
        const float sample_val = static_cast<float>(lp_state_ * env * gain_);
        for (int c = 0; c < ch; ++c) {
            out_interleaved[static_cast<size_t>(i) * static_cast<size_t>(ch) + static_cast<size_t>(c)] = sample_val;
        }
        ++rendered_frames_;
    }
}

} // namespace synaps::synth
