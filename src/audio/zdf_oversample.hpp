#pragma once

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace synaps::audio {

class ZdfSvfChannel {
public:
    void reset() {
        ic1_ = 0.0;
        ic2_ = 0.0;
    }

    void set_params(double sample_rate, double cutoff_hz, double q, const std::string& mode) {
        constexpr double kPi = 3.14159265358979323846;
        const double sr = std::max(8000.0, sample_rate);
        const double fc = std::clamp(cutoff_hz, 10.0, 0.45 * sr);
        const double res = std::clamp(q, 0.1, 16.0);
        const double g = std::tan(kPi * fc / sr);
        k_ = 1.0 / res;
        a1_ = 1.0 / (1.0 + g * (g + k_));
        a2_ = g * a1_;
        a3_ = g * a2_;
        mode_ = mode;
    }

    double process_sample(double x, double drive = 1.0) {
        const double v0 = std::tanh(x * std::max(0.05, drive));
        const double v3 = v0 - ic2_;
        const double v1 = a1_ * ic1_ + a2_ * v3;
        const double v2 = ic2_ + a2_ * ic1_ + a3_ * v3;
        ic1_ = 2.0 * v1 - ic1_;
        ic2_ = 2.0 * v2 - ic2_;

        if (mode_ == "hp") {
            return v0 - k_ * v1 - v2;
        }
        if (mode_ == "bp") {
            return v1;
        }
        return v2;
    }

private:
    double ic1_ = 0.0;
    double ic2_ = 0.0;
    double k_ = 1.414;
    double a1_ = 0.0;
    double a2_ = 0.0;
    double a3_ = 0.0;
    std::string mode_ = "lp";
};

class Oversample2xChannel {
public:
    void reset() {
        prev_in_ = 0.0;
        lp_state_ = 0.0;
    }

    // 2x Oversampling mit linearer Interpolation und 1-Pole-Anti-Aliasing-Tiefpass
    template <typename StageFn>
    double process_sample(double x, StageFn&& stage_fn, double post_lp_hz = 16000.0, double os_sample_rate = 96000.0) {
        constexpr double kPi = 3.14159265358979323846;
        const double mid_in = 0.5 * (prev_in_ + x);
        prev_in_ = x;

        const double y0 = stage_fn(mid_in);
        const double y1 = stage_fn(x);
        const double avg = 0.5 * (y0 + y1);

        const double fc = std::clamp(post_lp_hz, 80.0, 0.45 * os_sample_rate);
        const double alpha = 1.0 - std::exp(-2.0 * kPi * fc / os_sample_rate);
        lp_state_ += alpha * (avg - lp_state_);
        return lp_state_;
    }

private:
    double prev_in_ = 0.0;
    double lp_state_ = 0.0;
};

} // namespace synaps::audio
