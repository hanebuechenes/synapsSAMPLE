#include "synth/pluck_synth_voice.hpp"
#include "synth/voice_pitch.hpp"

#include <algorithm>
#include <cmath>
#include <random>

namespace synaps::synth {

void PluckSynthVoice::prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) {
    ctx_ = ctx;
    freq_hz_ = resolve_voice_freq_hz(params, 196.0);
    duration_sec_ = (params.is_object() && params.contains("duration_sec") && params["duration_sec"].is_number())
        ? std::max(0.05, params["duration_sec"].get<double>())
        : 0.85;
    gain_ = (params.is_object() && params.contains("gain") && params["gain"].is_number())
        ? std::clamp(params["gain"].get<double>(), 0.0, 2.0)
        : 0.72;
    damping_ = (params.is_object() && params.contains("damping") && params["damping"].is_number())
        ? std::clamp(params["damping"].get<double>(), 0.05, 0.95)
        : 0.45;
}

void PluckSynthVoice::reset(uint64_t seed) {
    seed_ = seed;
    const double sr = std::max(8000.0, static_cast<double>(ctx_.sample_rate));
    const size_t n = std::max<size_t>(4, static_cast<size_t>(std::llround(sr / std::max(20.0, freq_hz_))));
    delay_line_.assign(n, 0.0);

    std::mt19937_64 rng(seed_);
    std::uniform_real_distribution<double> dist(-1.0, 1.0);
    for (size_t i = 0; i < n; ++i) {
        delay_line_[i] = dist(rng);
    }
    write_idx_ = 0;
    prev_sample_ = 0.0;
    rendered_frames_ = 0;
}

void PluckSynthVoice::render_interleaved(std::vector<float>& out_interleaved, int num_frames) {
    const int ch = std::max(1, ctx_.channels);
    const double sr = std::max(8000.0, static_cast<double>(ctx_.sample_rate));
    const int total_frames = static_cast<int>(std::llround(duration_sec_ * sr));
    out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(ch), 0.0f);

    if (delay_line_.empty()) return;
    const size_t n = delay_line_.size();
    const double decay = 0.996;
    const double blend = std::clamp(1.0 - damping_, 0.1, 0.9);

    for (int i = 0; i < num_frames; ++i) {
        if (rendered_frames_ >= total_frames) break;

        const double cur = delay_line_[write_idx_];
        const double filtered = decay * (blend * cur + (1.0 - blend) * prev_sample_);
        prev_sample_ = cur;
        delay_line_[write_idx_] = filtered;
        write_idx_ = (write_idx_ + 1) % n;

        const float sample_val = static_cast<float>(std::tanh(cur * 1.2) * gain_);
        for (int c = 0; c < ch; ++c) {
            out_interleaved[static_cast<size_t>(i) * static_cast<size_t>(ch) + static_cast<size_t>(c)] = sample_val;
        }
        ++rendered_frames_;
    }
}

} // namespace synaps::synth
