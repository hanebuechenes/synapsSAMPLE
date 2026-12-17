#include "capture/hardware_capture.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace synaps::capture {
namespace {

std::string to_hex2(int v) {
    std::ostringstream oss;
    oss << std::hex << std::uppercase << std::setfill('0') << std::setw(2) << (v & 0xFF);
    return oss.str();
}

} // namespace

void HardwareCaptureVoice::prepare(const synaps::audio::RenderContext& ctx, const json& params) {
    ctx_ = ctx;
    cfg_.midi_port = params.value("midi_port", std::string(""));
    cfg_.midi_channel = std::clamp(params.value("midi_channel", 1), 1, 16);
    cfg_.midi_note = std::clamp(params.value("midi_note", 60), 0, 127);
    cfg_.midi_velocity = std::clamp(params.value("midi_velocity", 100), 1, 127);
    cfg_.note_gate_ms = std::clamp(params.value("note_gate_ms", 120), 1, 10000);
    cfg_.alsa_device = params.value("alsa_device", std::string(""));
    cfg_.pre_roll_sec = std::clamp(params.value("pre_roll_sec", 0.02), 0.0, 2.0);
    cfg_.capture_sec = std::clamp(params.value("capture_sec", 0.6), 0.05, 30.0);
    cfg_.dry_run_fallback = params.value("dry_run_fallback", true);

    captured_interleaved_.clear();
    rendered_frames_ = 0;
    triggered_ = false;
}

void HardwareCaptureVoice::reset(uint64_t seed) {
    seed_ = seed;
    rendered_frames_ = 0;
    triggered_ = false;
    captured_interleaved_.clear();
}

void HardwareCaptureVoice::send_midi_note_on_off() const {
    if (cfg_.midi_port.empty()) {
        return;
    }
    const int ch0 = cfg_.midi_channel - 1;
    const std::string note_on_hex = to_hex2(0x90 | ch0) + " " + to_hex2(cfg_.midi_note) + " " + to_hex2(cfg_.midi_velocity);
    const std::string note_off_hex = to_hex2(0x80 | ch0) + " " + to_hex2(cfg_.midi_note) + " 00";

    const std::string cmd_on = "amidi -p \"" + cfg_.midi_port + "\" -S \"" + note_on_hex + "\" >/dev/null 2>&1";
    const int rc_on = std::system(cmd_on.c_str());
    if (rc_on != 0) {
        throw std::runtime_error("MIDI Note-On fehlgeschlagen auf Port: " + cfg_.midi_port);
    }

    const int gate_us = cfg_.note_gate_ms * 1000;
    const std::string cmd_sleep_off = "sleep " + std::to_string(static_cast<double>(gate_us) / 1e6) +
                                    " && amidi -p \"" + cfg_.midi_port + "\" -S \"" + note_off_hex + "\" >/dev/null 2>&1";
    const int rc_off = std::system(cmd_sleep_off.c_str());
    if (rc_off != 0) {
        throw std::runtime_error("MIDI Note-Off fehlgeschlagen auf Port: " + cfg_.midi_port);
    }
}

void HardwareCaptureVoice::record_from_alsa_or_fallback() {
    const int total_cap_frames = std::max(1, static_cast<int>(std::llround((cfg_.pre_roll_sec + cfg_.capture_sec) * ctx_.sample_rate)));
    const int ch = std::max(1, ctx_.channels);
    captured_interleaved_.assign(static_cast<size_t>(total_cap_frames) * static_cast<size_t>(ch), 0.0f);

    if (!cfg_.alsa_device.empty()) {
        const fs::path tmp_wav = fs::temp_directory_path() / ("synapssample_cap_" + std::to_string(seed_) + "_" + std::to_string(ctx_.item_index) + ".wav");
        const std::string cmd = "arecord -q -D \"" + cfg_.alsa_device + "\" -f FLOAT_LE -c " + std::to_string(ch) +
                                " -r " + std::to_string(ctx_.sample_rate) + " -d " +
                                std::to_string(std::max(1, static_cast<int>(std::ceil(cfg_.pre_roll_sec + cfg_.capture_sec)))) +
                                " -t wav \"" + tmp_wav.string() + "\" >/dev/null 2>&1";
        const int rc = std::system(cmd.c_str());
        if (rc != 0) {
            if (!cfg_.dry_run_fallback) {
                throw std::runtime_error("ALSA arecord fehlgeschlagen auf Geraet: " + cfg_.alsa_device);
            }
        } else if (fs::exists(tmp_wav)) {
            std::ifstream ifs(tmp_wav, std::ios::binary);
            ifs.seekg(0, std::ios::end);
            const size_t fsize = static_cast<size_t>(ifs.tellg());
            if (fsize > 44) {
                const size_t pcm_bytes = fsize - 44;
                const size_t num_floats = std::min(captured_interleaved_.size(), pcm_bytes / sizeof(float));
                ifs.seekg(44, std::ios::beg);
                ifs.read(reinterpret_cast<char*>(captured_interleaved_.data()), static_cast<std::streamsize>(num_floats * sizeof(float)));
            }
            fs::remove(tmp_wav);
            return;
        }
    }

    if (!cfg_.dry_run_fallback) {
        throw std::runtime_error("Kein ALSA-Geraet angegeben und dry_run_fallback=false.");
    }

    // Deterministischer Test-Impuls + Sinus-Burst bei fehlender Hardware
    const double base_freq = 55.0 + static_cast<double>(cfg_.midi_note % 24) * 11.0 + static_cast<double>(seed_ % 17) * 0.5;
    const int pre_frames = static_cast<int>(std::llround(cfg_.pre_roll_sec * ctx_.sample_rate));
    const int gate_frames = static_cast<int>(std::llround((cfg_.note_gate_ms / 1000.0) * ctx_.sample_rate));
    constexpr double kTwoPi = 6.28318530717958647692;

    for (int f = pre_frames; f < total_cap_frames; ++f) {
        const int rel_f = f - pre_frames;
        const double env = (rel_f < gate_frames)
                               ? (1.0 - 0.5 * (static_cast<double>(rel_f) / static_cast<double>(std::max(1, gate_frames))))
                               : (0.5 * std::exp(-4.5 * static_cast<double>(rel_f - gate_frames) / std::max(1.0, 0.35 * ctx_.sample_rate)));
        const double phase = kTwoPi * base_freq * (static_cast<double>(rel_f) / static_cast<double>(ctx_.sample_rate));
        const float sample = static_cast<float>(0.35 * env * std::sin(phase));
        for (int c = 0; c < ch; ++c) {
            captured_interleaved_[static_cast<size_t>(f) * static_cast<size_t>(ch) + static_cast<size_t>(c)] = sample;
        }
    }
}

void HardwareCaptureVoice::render_interleaved(std::vector<float>& out_interleaved, int num_frames) {
    const int ch = std::max(1, ctx_.channels);
    out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(ch), 0.0f);

    if (!triggered_) {
        triggered_ = true;
        send_midi_note_on_off();
        record_from_alsa_or_fallback();
    }

    const int cap_frames = static_cast<int>(captured_interleaved_.size()) / ch;
    for (int f = 0; f < num_frames; ++f) {
        const int src_f = rendered_frames_ + f;
        if (src_f >= cap_frames) {
            break;
        }
        for (int c = 0; c < ch; ++c) {
            out_interleaved[static_cast<size_t>(f) * static_cast<size_t>(ch) + static_cast<size_t>(c)] =
                captured_interleaved_[static_cast<size_t>(src_f) * static_cast<size_t>(ch) + static_cast<size_t>(c)];
        }
    }
    rendered_frames_ += num_frames;
}

} // namespace synaps::capture
