#include "synth/sub_drone_voice.hpp"
#include "synth/synaps_drum_voice.hpp"
#include "synth/supersaw_synth_voice.hpp"
#include "synth/pluck_synth_voice.hpp"
#include "synth/fm_bell_voice.hpp"
#pragma once

#include "audio/dsp_interfaces.hpp"
#include "audio/zdf_oversample.hpp"
#include "audio/synapsdsp_bridge.hpp"
#include "capture/hardware_capture.hpp"

#include <algorithm>
#include <cmath>
#include <memory>
#include <random>
#include <string>
#include <vector>
#include "synth/bass_synth_voice.hpp"
#include "synth/pad_synth_voice.hpp"
#include "synth/piano_synth_voice.hpp"

namespace synaps::audio {

class KickSynthVoice final : public IVoice {
public:
    std::string id() const override { return "kick_synth_voice"; }

    void prepare(const RenderContext& ctx, const nlohmann::json& params) override {
        sample_rate_ = ctx.sample_rate;
        channels_ = ctx.channels;
        item_index_ = ctx.item_index;
        duration_sec_ = params.value("duration_sec", 0.35);
        start_freq_ = params.value("start_freq_hz", 145.0 + static_cast<double>(item_index_ % 6) * 12.0);
        end_freq_ = params.value("end_freq_hz", 46.0);
        gain_ = params.value("gain", 0.72);
    }

    void reset(uint64_t seed) override {
        rng_.seed(seed);
        std::uniform_real_distribution<double> dist(0.2, 0.75);
        drive_ = dist(rng_);
        phase_ = 0.0;
        frame_pos_ = 0;
    }

    void render_interleaved(std::vector<float>& out_interleaved, int num_frames) override {
        constexpr double kPi = 3.14159265358979323846;
        const int total_frames = std::max(1, static_cast<int>(std::llround(duration_sec_ * sample_rate_)));
        out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(channels_), 0.0f);

        for (int f = 0; f < num_frames; ++f) {
            const int abs_f = frame_pos_ + f;
            if (abs_f >= total_frames) {
                break;
            }
            const double t = static_cast<double>(abs_f) / static_cast<double>(sample_rate_);
            const double progress = static_cast<double>(abs_f) / static_cast<double>(total_frames);

            const double pitch_env = std::exp(-t * 18.0);
            const double freq = end_freq_ + (start_freq_ - end_freq_) * pitch_env;
            const double amp_env = std::exp(-t * 9.5) * (1.0 - std::pow(progress, 4.0));

            phase_ += (2.0 * kPi * freq) / static_cast<double>(sample_rate_);
            if (phase_ > 2.0 * kPi) {
                phase_ -= 2.0 * kPi;
            }

            const double raw = std::sin(phase_) * (1.0 + drive_ * 2.5);
            const double sample_val = std::tanh(raw) * amp_env * gain_;

            for (int c = 0; c < channels_; ++c) {
                out_interleaved[static_cast<size_t>(f) * static_cast<size_t>(channels_) + static_cast<size_t>(c)] =
                    static_cast<float>(sample_val);
            }
        }
        frame_pos_ += num_frames;
    }

private:
    int sample_rate_ = 48000;
    int channels_ = 2;
    int item_index_ = 0;
    double duration_sec_ = 0.35;
    double start_freq_ = 145.0;
    double end_freq_ = 46.0;
    double gain_ = 0.72;
    double drive_ = 0.4;
    double phase_ = 0.0;
    int frame_pos_ = 0;
    std::mt19937_64 rng_;
};

class AirWindVoice final : public IVoice {
public:
    std::string id() const override { return "air_wind_voice"; }

    void prepare(const RenderContext& ctx, const nlohmann::json& params) override {
        sample_rate_ = ctx.sample_rate;
        channels_ = ctx.channels;
        duration_sec_ = params.value("duration_sec", 1.2);
        base_cutoff_hz_ = params.value("cutoff_hz", 650.0);
        gust_rate_hz_ = params.value("gust_rate_hz", 1.3);
        gain_ = params.value("gain", 0.55);
    }

    void reset(uint64_t seed) override {
        rng_.seed(seed);
        lp_l_ = 0.0;
        lp_r_ = 0.0;
        lfo_phase_ = 0.0;
        frame_pos_ = 0;
    }

    void render_interleaved(std::vector<float>& out_interleaved, int num_frames) override {
        constexpr double kPi = 3.14159265358979323846;
        const int total_frames = std::max(1, static_cast<int>(std::llround(duration_sec_ * sample_rate_)));
        out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(channels_), 0.0f);

        std::uniform_real_distribution<double> white_dist(-1.0, 1.0);

        for (int f = 0; f < num_frames; ++f) {
            const int abs_f = frame_pos_ + f;
            if (abs_f >= total_frames) {
                break;
            }
            const double t = static_cast<double>(abs_f) / static_cast<double>(sample_rate_);
            const double fade_in = std::min(1.0, t / 0.05);
            const double fade_out = std::min(1.0, (static_cast<double>(total_frames - abs_f) / sample_rate_) / 0.08);
            const double env = fade_in * fade_out;

            lfo_phase_ += (2.0 * kPi * gust_rate_hz_) / static_cast<double>(sample_rate_);
            if (lfo_phase_ > 2.0 * kPi) {
                lfo_phase_ -= 2.0 * kPi;
            }
            const double gust = 0.5 + 0.5 * std::sin(lfo_phase_);
            const double cutoff = std::max(80.0, base_cutoff_hz_ * (0.4 + 1.2 * gust));
            const double alpha = 1.0 - std::exp(-2.0 * kPi * cutoff / static_cast<double>(sample_rate_));

            const double n_l = white_dist(rng_);
            const double n_r = (channels_ > 1) ? white_dist(rng_) : n_l;

            lp_l_ += alpha * (n_l - lp_l_);
            lp_r_ += alpha * (n_r - lp_r_);

            const double out_l = lp_l_ * env * gain_;
            const double out_r = lp_r_ * env * gain_;

            out_interleaved[static_cast<size_t>(f) * static_cast<size_t>(channels_) + 0] = static_cast<float>(out_l);
            if (channels_ > 1) {
                out_interleaved[static_cast<size_t>(f) * static_cast<size_t>(channels_) + 1] = static_cast<float>(out_r);
            }
        }
        frame_pos_ += num_frames;
    }

private:
    int sample_rate_ = 48000;
    int channels_ = 2;
    double duration_sec_ = 1.2;
    double base_cutoff_hz_ = 650.0;
    double gust_rate_hz_ = 1.3;
    double gain_ = 0.55;
    double lp_l_ = 0.0;
    double lp_r_ = 0.0;
    double lfo_phase_ = 0.0;
    int frame_pos_ = 0;
    std::mt19937_64 rng_;
};

class DriveModifier final : public IModifier {
public:
    std::string id() const override { return "drive_modifier"; }

    void prepare(const RenderContext& ctx, const nlohmann::json& params) override {
        channels_ = ctx.channels;
        drive_ = params.value("drive", 1.0);
        dry_wet_ = std::clamp(params.value("dry_wet", 1.0), 0.0, 1.0);
    }

    void reset(uint64_t /*seed*/) override {}

    void process_interleaved(std::vector<float>& io_interleaved, int num_frames) override {
        if (dry_wet_ <= 0.0 || drive_ <= 1.0) {
            return;
        }
        const double norm_factor = 1.0 / std::tanh(drive_);
        const int total_samples = num_frames * channels_;
        for (int i = 0; i < total_samples && i < static_cast<int>(io_interleaved.size()); ++i) {
            const double dry = static_cast<double>(io_interleaved[static_cast<size_t>(i)]);
            const double wet = std::tanh(dry * drive_) * norm_factor;
            const double mixed = dry * (1.0 - dry_wet_) + wet * dry_wet_;
            io_interleaved[static_cast<size_t>(i)] = static_cast<float>(mixed);
        }
    }

private:
    int channels_ = 2;
    double drive_ = 1.0;
    double dry_wet_ = 1.0;
};

class SvfFilterModifier final : public IModifier {
public:
    std::string id() const override { return "svf_filter_modifier"; }

    void prepare(const RenderContext& ctx, const nlohmann::json& params) override {
        sample_rate_ = std::max(8000, ctx.sample_rate);
        channels_ = std::max(1, ctx.channels);
        mode_ = params.value("mode", std::string("lp")); // "lp", "hp", "bp"
        cutoff_hz_ = std::clamp(params.value("cutoff_hz", 1200.0), 20.0, 0.45 * static_cast<double>(sample_rate_));
        q_ = std::clamp(params.value("q", 0.707), 0.1, 12.0);
        drive_ = std::clamp(params.value("drive", 1.0), 0.1, 8.0);
        dry_wet_ = std::clamp(params.value("dry_wet", 1.0), 0.0, 1.0);
        recompute_coeffs();
    }

    void reset(uint64_t /*seed*/) override {
        ic1_.assign(static_cast<size_t>(channels_), 0.0);
        ic2_.assign(static_cast<size_t>(channels_), 0.0);
    }

    void process_interleaved(std::vector<float>& io_interleaved, int num_frames) override {
        if (dry_wet_ <= 0.0) {
            return;
        }
        if (static_cast<int>(ic1_.size()) != channels_) {
            reset(0);
        }

        for (int f = 0; f < num_frames; ++f) {
            const size_t base = static_cast<size_t>(f) * static_cast<size_t>(channels_);
            for (int c = 0; c < channels_; ++c) {
                const size_t idx = base + static_cast<size_t>(c);
                if (idx >= io_interleaved.size()) {
                    break;
                }
                const double dry = static_cast<double>(io_interleaved[idx]);
                const double v0 = std::tanh(dry * drive_);

                const double v3 = v0 - ic2_[static_cast<size_t>(c)];
                const double v1 = a1_ * ic1_[static_cast<size_t>(c)] + a2_ * v3;
                const double v2 = ic2_[static_cast<size_t>(c)] + a2_ * ic1_[static_cast<size_t>(c)] + a3_ * v3;
                ic1_[static_cast<size_t>(c)] = 2.0 * v1 - ic1_[static_cast<size_t>(c)];
                ic2_[static_cast<size_t>(c)] = 2.0 * v2 - ic2_[static_cast<size_t>(c)];

                double y = v2; // lp
                if (mode_ == "hp") {
                    y = v0 - k_ * v1 - v2;
                } else if (mode_ == "bp") {
                    y = v1;
                }

                const double out_s = dry * (1.0 - dry_wet_) + y * dry_wet_;
                io_interleaved[idx] = static_cast<float>(out_s);
            }
        }
    }

private:
    void recompute_coeffs() {
        constexpr double kPi = 3.14159265358979323846;
        const double g = std::tan(kPi * cutoff_hz_ / static_cast<double>(sample_rate_));
        k_ = 1.0 / q_;
        a1_ = 1.0 / (1.0 + g * (g + k_));
        a2_ = g * a1_;
        a3_ = g * a2_;
    }

    int sample_rate_ = 48000;
    int channels_ = 2;
    std::string mode_ = "lp";
    double cutoff_hz_ = 1200.0;
    double q_ = 0.707;
    double drive_ = 1.0;
    double dry_wet_ = 1.0;
    double k_ = 1.414;
    double a1_ = 0.0;
    double a2_ = 0.0;
    double a3_ = 0.0;
    std::vector<double> ic1_;
    std::vector<double> ic2_;
};

class DelayModifier final : public IModifier {
public:
    std::string id() const override { return "delay_modifier"; }

    void prepare(const RenderContext& ctx, const nlohmann::json& params) override {
        sample_rate_ = std::max(8000, ctx.sample_rate);
        channels_ = std::max(1, ctx.channels);
        delay_ms_ = std::clamp(params.value("delay_ms", 180.0), 1.0, 2000.0);
        feedback_ = std::clamp(params.value("feedback", 0.35), 0.0, 0.95);
        damping_ = std::clamp(params.value("damping", 0.25), 0.0, 0.95);
        dry_wet_ = std::clamp(params.value("dry_wet", 0.35), 0.0, 1.0);

        const size_t max_samples = static_cast<size_t>(std::llround(2.1 * static_cast<double>(sample_rate_))) + 4;
        buf_.assign(static_cast<size_t>(channels_) * max_samples, 0.0);
        buf_len_ = max_samples;
        damp_state_.assign(static_cast<size_t>(channels_), 0.0);
        write_pos_ = 0;
    }

    void reset(uint64_t /*seed*/) override {
        std::fill(buf_.begin(), buf_.end(), 0.0);
        std::fill(damp_state_.begin(), damp_state_.end(), 0.0);
        write_pos_ = 0;
    }

    void process_interleaved(std::vector<float>& io_interleaved, int num_frames) override {
        if (buf_len_ == 0) {
            return;
        }
        const double delay_samples_d = std::clamp(
            (delay_ms_ / 1000.0) * static_cast<double>(sample_rate_),
            1.0,
            static_cast<double>(buf_len_ - 2)
        );
        const size_t delay_int = static_cast<size_t>(delay_samples_d);
        const double frac = delay_samples_d - static_cast<double>(delay_int);

        for (int f = 0; f < num_frames; ++f) {
            for (int c = 0; c < channels_; ++c) {
                const size_t idx = static_cast<size_t>(f) * static_cast<size_t>(channels_) + static_cast<size_t>(c);
                if (idx >= io_interleaved.size()) {
                    continue;
                }
                const double dry = static_cast<double>(io_interleaved[idx]);
                const size_t ch_off = static_cast<size_t>(c) * buf_len_;

                const size_t r0 = (write_pos_ + buf_len_ - delay_int) % buf_len_;
                const size_t r1 = (r0 + buf_len_ - 1) % buf_len_;
                const double s0 = buf_[ch_off + r0];
                const double s1 = buf_[ch_off + r1];
                const double delayed_raw = s0 + (s1 - s0) * frac;

                // Einfacher 1-Pole-Damping-Filter im Feedback-Pfad
                damp_state_[static_cast<size_t>(c)] =
                    damp_state_[static_cast<size_t>(c)] * damping_ + delayed_raw * (1.0 - damping_);
                const double fb_in = std::tanh(dry + damp_state_[static_cast<size_t>(c)] * feedback_);
                buf_[ch_off + write_pos_] = fb_in;

                const double out_s = dry * (1.0 - dry_wet_) + delayed_raw * dry_wet_;
                io_interleaved[idx] = static_cast<float>(out_s);
            }
            write_pos_ = (write_pos_ + 1) % buf_len_;
        }
    }

private:
    int sample_rate_ = 48000;
    int channels_ = 2;
    double delay_ms_ = 180.0;
    double feedback_ = 0.35;
    double damping_ = 0.25;
    double dry_wet_ = 0.35;
    size_t buf_len_ = 0;
    size_t write_pos_ = 0;
    std::vector<double> buf_;
    std::vector<double> damp_state_;
};


class TransientShaperModifier final : public IModifier {
public:
    std::string id() const override { return "transient_shaper_modifier"; }

    void prepare(const RenderContext& ctx, const nlohmann::json& params) override {
        sample_rate_ = std::max(8000, ctx.sample_rate);
        channels_ = std::max(1, ctx.channels);
        attack_amount_ = std::clamp(params.value("attack", 0.35), -1.0, 2.0);
        sustain_amount_ = std::clamp(params.value("sustain", 0.15), -1.0, 2.0);
        fast_ms_ = std::clamp(params.value("fast_ms", 4.0), 0.5, 50.0);
        slow_ms_ = std::clamp(params.value("slow_ms", 65.0), 10.0, 500.0);
        dry_wet_ = std::clamp(params.value("dry_wet", 1.0), 0.0, 1.0);
        reset(0);
    }

    void reset(uint64_t /*seed*/) override {
        env_fast_.assign(static_cast<size_t>(channels_), 0.0);
        env_slow_.assign(static_cast<size_t>(channels_), 0.0);
    }

    void process_interleaved(std::vector<float>& io_interleaved, int num_frames) override {
        if (dry_wet_ <= 0.0) {
            return;
        }
        if (static_cast<int>(env_fast_.size()) != channels_) {
            reset(0);
        }

        const double sr = static_cast<double>(sample_rate_);
        const double a_fast = 1.0 - std::exp(-1.0 / std::max(0.0005, (fast_ms_ / 1000.0) * sr));
        const double a_slow = 1.0 - std::exp(-1.0 / std::max(0.0050, (slow_ms_ / 1000.0) * sr));

        for (int f = 0; f < num_frames; ++f) {
            const size_t base = static_cast<size_t>(f) * static_cast<size_t>(channels_);
            for (int c = 0; c < channels_; ++c) {
                const size_t idx = base + static_cast<size_t>(c);
                if (idx >= io_interleaved.size()) {
                    break;
                }
                const double dry = static_cast<double>(io_interleaved[idx]);
                const double mag = std::abs(dry);

                double& ef = env_fast_[static_cast<size_t>(c)];
                double& es = env_slow_[static_cast<size_t>(c)];
                ef += a_fast * (mag - ef);
                es += a_slow * (mag - es);

                const double diff = ef - es;
                const double trans_gain = (diff > 0.0)
                    ? (1.0 + attack_amount_ * std::tanh(diff * 8.0))
                    : (1.0 + sustain_amount_ * std::tanh((-diff) * 8.0));

                const double clamped_gain = std::clamp(trans_gain, 0.05, 4.0);
                const double wet = std::tanh(dry * clamped_gain);
                io_interleaved[idx] = static_cast<float>(dry * (1.0 - dry_wet_) + wet * dry_wet_);
            }
        }
    }

private:
    int sample_rate_ = 48000;
    int channels_ = 2;
    double attack_amount_ = 0.35;
    double sustain_amount_ = 0.15;
    double fast_ms_ = 4.0;
    double slow_ms_ = 65.0;
    double dry_wet_ = 1.0;
    std::vector<double> env_fast_;
    std::vector<double> env_slow_;
};

class WavefolderModifier final : public IModifier {
public:
    std::string id() const override { return "wavefolder_modifier"; }

    void prepare(const RenderContext& ctx, const nlohmann::json& params) override {
        sample_rate_ = std::max(8000, ctx.sample_rate);
        channels_ = std::max(1, ctx.channels);
        fold_gain_ = std::clamp(params.value("fold_gain", 2.2), 0.1, 12.0);
        post_lp_hz_ = std::clamp(params.value("post_lp_hz", 7500.0), 120.0, 20000.0);
        dry_wet_ = std::clamp(params.value("dry_wet", 0.65), 0.0, 1.0);
        reset(0);
    }

    void reset(uint64_t /*seed*/) override {
        os_.assign(static_cast<size_t>(channels_), Oversample2xChannel{});
        for (auto& ch : os_) {
            ch.reset();
        }
    }

    void process_interleaved(std::vector<float>& io_interleaved, int num_frames) override {
        if (dry_wet_ <= 0.0) {
            return;
        }
        if (static_cast<int>(os_.size()) != channels_) {
            reset(0);
        }

        constexpr double kHalfPi = 1.57079632679489661923;
        const double os_sr = static_cast<double>(sample_rate_) * 2.0;

        for (int f = 0; f < num_frames; ++f) {
            const size_t base = static_cast<size_t>(f) * static_cast<size_t>(channels_);
            for (int c = 0; c < channels_; ++c) {
                const size_t idx = base + static_cast<size_t>(c);
                if (idx >= io_interleaved.size()) {
                    break;
                }
                const double dry = static_cast<double>(io_interleaved[idx]);
                const double folded = os_[static_cast<size_t>(c)].process_sample(
                    dry,
                    [this](double s) {
                        return std::sin(s * fold_gain_ * kHalfPi);
                    },
                    post_lp_hz_,
                    os_sr
                );
                io_interleaved[idx] = static_cast<float>(dry * (1.0 - dry_wet_) + folded * dry_wet_);
            }
        }
    }

private:
    int sample_rate_ = 48000;
    int channels_ = 2;
    double fold_gain_ = 2.2;
    double post_lp_hz_ = 7500.0;
    double dry_wet_ = 0.65;
    std::vector<Oversample2xChannel> os_;
};


class MidSideWidthModifier final : public IModifier {
public:
    std::string id() const override { return "mid_side_width_modifier"; }

    void prepare(const RenderContext& ctx, const nlohmann::json& params) override {
        sample_rate_ = std::max(8000, ctx.sample_rate);
        channels_ = std::max(1, ctx.channels);
        width_ = std::clamp(params.value("width", 1.25), 0.0, 3.0);
        mono_crossover_hz_ = std::clamp(params.value("mono_crossover_hz", 140.0), 40.0, 500.0);
        dry_wet_ = std::clamp(params.value("dry_wet", 1.0), 0.0, 1.0);
        reset(0);
    }

    void reset(uint64_t /*seed*/) override {
        lp_l_.assign(static_cast<size_t>(channels_), 0.0);
        lp_r_.assign(static_cast<size_t>(channels_), 0.0);
    }

    void process_interleaved(std::vector<float>& io_interleaved, int num_frames) override {
        if (channels_ < 2 || dry_wet_ <= 0.0) {
            return;
        }
        if (static_cast<int>(lp_l_.size()) != channels_ || static_cast<int>(lp_r_.size()) != channels_) {
            reset(0);
        }

        const double sr = static_cast<double>(sample_rate_);
        const double omega = 2.0 * 3.14159265358979323846 * mono_crossover_hz_ / sr;
        const double alpha = std::clamp(omega / (1.0 + omega), 0.0, 0.999999);

        for (int f = 0; f < num_frames; ++f) {
            const size_t base = static_cast<size_t>(f) * static_cast<size_t>(channels_);
            if (base + 1 >= io_interleaved.size()) {
                break;
            }

            const double in_l = static_cast<double>(io_interleaved[base]);
            const double in_r = static_cast<double>(io_interleaved[base + 1]);

            double& z_l = lp_l_[0];
            double& z_r = lp_r_[0];
            z_l += alpha * (in_l - z_l);
            z_r += alpha * (in_r - z_r);

            const double low_mono = 0.5 * (z_l + z_r);
            const double hi_l = in_l - z_l;
            const double hi_r = in_r - z_r;

            const double mid_hi = 0.5 * (hi_l + hi_r);
            const double side_hi = 0.5 * (hi_l - hi_r) * width_;

            const double wet_l = low_mono + (mid_hi + side_hi);
            const double wet_r = low_mono + (mid_hi - side_hi);

            io_interleaved[base] = static_cast<float>(in_l * (1.0 - dry_wet_) + wet_l * dry_wet_);
            io_interleaved[base + 1] = static_cast<float>(in_r * (1.0 - dry_wet_) + wet_r * dry_wet_);
        }
    }

private:
    int sample_rate_ = 48000;
    int channels_ = 2;
    double width_ = 1.25;
    double mono_crossover_hz_ = 140.0;
    double dry_wet_ = 1.0;
    std::vector<double> lp_l_;
    std::vector<double> lp_r_;
};

inline std::unique_ptr<IVoice> make_voice(const std::string& voice_id) {
    if (voice_id == "hardware_capture_voice") {
        return std::make_unique<synaps::capture::HardwareCaptureVoice>();
    }
    if (voice_id == "air_wind_voice") {
        return std::make_unique<AirWindVoice>();
    }
    if (voice_id == "bass_synth_voice") return std::make_unique<synaps::synth::BassSynthVoice>();
    if (voice_id == "pad_synth_voice") return std::make_unique<synaps::synth::PadSynthVoice>();
    if (voice_id == "piano_synth_voice") return std::make_unique<synaps::synth::PianoSynthVoice>();
    if (voice_id == "fm_bell_voice") return std::make_unique<synaps::synth::FmBellVoice>();
    if (voice_id == "pluck_synth_voice") return std::make_unique<synaps::synth::PluckSynthVoice>();
    if (voice_id == "supersaw_synth_voice") return std::make_unique<synaps::synth::SupersawSynthVoice>();
    if (voice_id == "sub_drone_voice") return std::make_unique<synaps::synth::SubDroneVoice>();
    if (voice_id == "synapsdsp_voice") return std::make_unique<SynapsDspVoice>();
    if (voice_id == "synaps_drum_voice") return std::make_unique<synaps::synth::SynapsDrumVoice>();
    return std::make_unique<KickSynthVoice>();
}

inline std::unique_ptr<IModifier> make_modifier(const std::string& mod_id) {
    if (mod_id == "svf_filter_modifier") {
        return std::make_unique<SvfFilterModifier>();
    }
    if (mod_id == "drive_modifier") {
        return std::make_unique<DriveModifier>();
    }
    if (mod_id == "delay_modifier") {
        return std::make_unique<DelayModifier>();
    }
    if (mod_id == "synapsdsp_modifier") {
        return std::make_unique<SynapsDspModifier>();
    }
    if (mod_id == "transient_shaper_modifier") {
        return std::make_unique<TransientShaperModifier>();
    }
    if (mod_id == "wavefolder_modifier") {
        return std::make_unique<WavefolderModifier>();
    }
    return nullptr;
}

} // namespace synaps::audio
