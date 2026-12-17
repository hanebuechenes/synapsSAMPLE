#include "synth/synaps_drum_voice.hpp"

#include <algorithm>
#include <cmath>

namespace synaps::synth {

void SynapsDrumVoice::prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) {
    sample_rate_ = std::max(8000, ctx.sample_rate);
    channels_ = std::max(1, ctx.channels);
    item_index_ = std::max(0, ctx.item_index);

    duration_sec_ = std::clamp(params.value("duration_sec", 0.40), 0.02, 10.0);
    base_freq_hz_ = std::clamp(params.value("base_freq_hz", 52.0), 20.0, 4000.0);
    pitch_env_oct_ = std::clamp(params.value("pitch_env_oct", 2.2), 0.0, 6.0);
    pitch_decay_ms_ = std::clamp(params.value("pitch_decay_ms", 28.0), 1.0, 2000.0);
    amp_decay_ms_ = std::clamp(params.value("amp_decay_ms", 260.0), 5.0, 8000.0);

    fm_ratio_ = std::clamp(params.value("fm_ratio", 1.41421356), 0.1, 16.0);
    fm_amount_ = std::clamp(params.value("fm_amount", 0.35), 0.0, 8.0);
    fm_decay_ms_ = std::clamp(params.value("fm_decay_ms", 35.0), 1.0, 2000.0);

    noise_mix_ = std::clamp(params.value("noise_mix", 0.18), 0.0, 1.0);
    noise_decay_ms_ = std::clamp(params.value("noise_decay_ms", 14.0), 1.0, 1500.0);
    noise_hp_hz_ = std::clamp(params.value("noise_hp_hz", 1800.0), 80.0, 0.45 * static_cast<double>(sample_rate_));

    filter_cutoff_hz_ = std::clamp(params.value("filter_cutoff_hz", 2400.0), 40.0, 0.45 * static_cast<double>(sample_rate_));
    filter_q_ = std::clamp(params.value("filter_q", 0.85), 0.1, 12.0);
    drive_ = std::clamp(params.value("drive", 1.4), 0.1, 10.0);
    gain_ = std::clamp(params.value("gain", 0.80), 0.0, 1.5);
    humanize_pct_ = std::clamp(params.value("humanize_pct", 4.0), 0.0, 25.0);

    filters_.resize(static_cast<size_t>(channels_));
}

void SynapsDrumVoice::reset(uint64_t seed) {
    seed_ = seed ^ (static_cast<uint64_t>(item_index_) * 0x9e3779b97f4a7c15ULL);
    rng_.seed(seed_);

    const double span = humanize_pct_ / 100.0;
    std::uniform_real_distribution<double> u(-span, span);
    h_pitch_decay_ = std::max(0.25, 1.0 + u(rng_));
    h_amp_decay_ = std::max(0.25, 1.0 + u(rng_));
    h_cutoff_ = std::max(0.35, 1.0 + u(rng_));
    h_fm_ = std::max(0.0, 1.0 + u(rng_));

    carrier_phase_ = 0.0;
    mod_phase_ = 0.0;
    hp_state_l_ = 0.0;
    hp_state_r_ = 0.0;
    prev_noise_l_ = 0.0;
    prev_noise_r_ = 0.0;
    frame_pos_ = 0;

    for (auto& f : filters_) {
        f.reset();
    }
}

void SynapsDrumVoice::render_interleaved(std::vector<float>& out_interleaved, int num_frames) {
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kTwoPi = 2.0 * kPi;

    const int total_frames = std::max(1, static_cast<int>(std::llround(duration_sec_ * static_cast<double>(sample_rate_))));
    out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(channels_), 0.0f);

    std::uniform_real_distribution<double> noise_dist(-1.0, 1.0);
    const double sr = static_cast<double>(sample_rate_);

    const double p_tau = std::max(0.0005, (pitch_decay_ms_ * h_pitch_decay_) / 1000.0);
    const double a_tau = std::max(0.0010, (amp_decay_ms_ * h_amp_decay_) / 1000.0);
    const double fm_tau = std::max(0.0005, fm_decay_ms_ / 1000.0);
    const double n_tau = std::max(0.0005, noise_decay_ms_ / 1000.0);

    // 1-Pole Highpass fuer Noise-Transient
    const double rc = 1.0 / (kTwoPi * std::max(40.0, noise_hp_hz_));
    const double dt = 1.0 / sr;
    const double hp_alpha = rc / (rc + dt);

    for (int f = 0; f < num_frames; ++f) {
        const int abs_f = frame_pos_ + f;
        if (abs_f >= total_frames) {
            break;
        }
        const double t = static_cast<double>(abs_f) / sr;
        const double progress = static_cast<double>(abs_f) / static_cast<double>(total_frames);

        const double pitch_env = std::exp(-t / p_tau);
        const double amp_env = std::exp(-t / a_tau) * (1.0 - std::pow(progress, 4.0));
        const double fm_env = std::exp(-t / fm_tau);
        const double noise_env = std::exp(-t / n_tau);

        const double freq = base_freq_hz_ * std::pow(2.0, pitch_env_oct_ * pitch_env);
        const double mod_freq = freq * fm_ratio_;

        mod_phase_ += (kTwoPi * mod_freq) / sr;
        if (mod_phase_ >= kTwoPi) {
            mod_phase_ -= kTwoPi;
        }
        const double fm_dev = fm_amount_ * h_fm_ * fm_env * std::sin(mod_phase_);

        carrier_phase_ += (kTwoPi * freq) / sr + fm_dev;
        if (carrier_phase_ >= kTwoPi) {
            carrier_phase_ -= kTwoPi;
        }
        if (carrier_phase_ < 0.0) {
            carrier_phase_ += kTwoPi;
        }

        const double body = std::sin(carrier_phase_) * amp_env;

        const double raw_l = noise_dist(rng_);
        const double raw_r = (channels_ > 1) ? noise_dist(rng_) : raw_l;

        hp_state_l_ = hp_alpha * (hp_state_l_ + raw_l - prev_noise_l_);
        prev_noise_l_ = raw_l;

        hp_state_r_ = hp_alpha * (hp_state_r_ + raw_r - prev_noise_r_);
        prev_noise_r_ = raw_r;

        const double n_l = hp_state_l_ * noise_env * noise_mix_;
        const double n_r = hp_state_r_ * noise_env * noise_mix_;

        // Filter-Cutoff folgt Pitch/Transient-Envelope leicht fuer mehr Punch
        const double dyn_cutoff = filter_cutoff_hz_ * h_cutoff_ * (0.35 + 0.65 * std::pow(pitch_env, 0.5) + 0.35 * amp_env);

        for (int c = 0; c < channels_; ++c) {
            filters_[static_cast<size_t>(c)].set_params(sr, dyn_cutoff, filter_q_, "lp");
            const double mix_in = (c == 0) ? (body + n_l) : (body + n_r);
            const double filtered = filters_[static_cast<size_t>(c)].process_sample(mix_in, drive_);
            const double out_s = filtered * gain_;
            out_interleaved[static_cast<size_t>(f) * static_cast<size_t>(channels_) + static_cast<size_t>(c)] =
                static_cast<float>(out_s);
        }
    }

    frame_pos_ += num_frames;
}

} // namespace synaps::synth
