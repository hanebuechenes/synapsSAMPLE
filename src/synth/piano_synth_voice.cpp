#include "synth/piano_synth_voice.hpp"
#include "synth/voice_pitch.hpp"

#include <algorithm>
#include <cmath>

namespace synaps::synth {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

void PianoSynthVoice::prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) {
    ctx_ = ctx;
    freq_hz_ = resolve_voice_freq_hz(params, 261.625565);
    duration_sec_ = (params.is_object() && params.contains("duration_sec") && params["duration_sec"].is_number())
        ? std::max(0.05, params["duration_sec"].get<double>())
        : 0.9;
    gain_ = (params.is_object() && params.contains("gain") && params["gain"].is_number())
        ? std::clamp(params["gain"].get<double>(), 0.0, 2.0)
        : 0.75;
    brightness_ = (params.is_object() && params.contains("brightness") && params["brightness"].is_number())
        ? std::clamp(params["brightness"].get<double>(), 0.0, 1.0)
        : 0.7;
}

void PianoSynthVoice::reset(uint64_t seed) {
    seed_ = seed;
    for (size_t k = 0; k < phases_.size(); ++k) {
        phases_[k] = static_cast<double>((seed_ * 17 + k * 91) % 1000) / 1000.0;
    }
    rendered_frames_ = 0;
}

void PianoSynthVoice::render_interleaved(std::vector<float>& out_interleaved, int num_frames) {
    const int ch = std::max(1, ctx_.channels);
    const double sr = std::max(8000.0, static_cast<double>(ctx_.sample_rate));
    const int total_frames = static_cast<int>(std::llround(duration_sec_ * sr));
    out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(ch), 0.0f);

    const double harm_mult[4] = {1.0, 2.0, 3.0, 4.0};
    const double base_weights[4] = {
        0.65,
        0.30 * (0.35 + 0.65 * brightness_),
        0.15 * (0.20 + 0.80 * brightness_),
        0.08 * (0.10 + 0.90 * brightness_)
    };
    const double decay_rates[4] = {2.4, 4.2, 6.8, 10.5};

    const int hammer_frames = std::max(1, static_cast<int>(std::llround(0.004 * sr)));

    for (int i = 0; i < num_frames; ++i) {
        if (rendered_frames_ >= total_frames) {
            break;
        }
        const double t_sec = static_cast<double>(rendered_frames_) / sr;
        const double hammer = std::min(1.0, static_cast<double>(rendered_frames_) / static_cast<double>(hammer_frames));
        const double strike_click = hammer * std::exp(-t_sec * 140.0) * 0.25 * brightness_;

        double sig = strike_click;
        for (size_t k = 0; k < 4; ++k) {
            const double f_part = freq_hz_ * harm_mult[k];
            if (f_part < sr * 0.48) {
                const double env_k = hammer * std::exp(-t_sec * decay_rates[k]);
                sig += base_weights[k] * env_k * std::sin(2.0 * kPi * phases_[k]);
                phases_[k] += f_part / sr;
                if (phases_[k] >= 1.0) phases_[k] -= 1.0;
            }
        }

        const float sample_val = static_cast<float>(std::tanh(sig) * gain_);
        for (int c = 0; c < ch; ++c) {
            out_interleaved[static_cast<size_t>(i) * static_cast<size_t>(ch) + static_cast<size_t>(c)] = sample_val;
        }
        ++rendered_frames_;
    }
}

} // namespace synaps::synth
