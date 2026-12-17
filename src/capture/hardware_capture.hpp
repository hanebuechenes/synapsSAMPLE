#pragma once

#include "audio/dsp_interfaces.hpp"

#include <string>
#include <vector>

namespace synaps::capture {

struct CaptureConfig {
    std::string midi_port;          // z. B. "hw:1,0,0" oder leer
    int midi_channel = 1;           // 1..16
    int midi_note = 60;             // 0..127
    int midi_velocity = 100;        // 1..127
    int note_gate_ms = 120;
    std::string alsa_device;        // z. B. "plughw:CARD=USB,DEV=0" oder leer fuer Fallback
    double pre_roll_sec = 0.02;
    double capture_sec = 0.6;
    bool dry_run_fallback = true;   // erzeugt deterministischen Fallback-Ton ohne ALSA-Geraet
};

class HardwareCaptureVoice final : public synaps::audio::IVoice {
public:
    std::string id() const override { return "hardware_capture_voice"; }
    void prepare(const synaps::audio::RenderContext& ctx, const nlohmann::json& params) override;
    void reset(uint64_t seed) override;
    void render_interleaved(std::vector<float>& out_interleaved, int num_frames) override;

private:
    synaps::audio::RenderContext ctx_{};
    CaptureConfig cfg_{};
    uint64_t seed_ = 1;
    int rendered_frames_ = 0;
    bool triggered_ = false;
    std::vector<float> captured_interleaved_;

    void send_midi_note_on_off() const;
    void record_from_alsa_or_fallback();
};

} // namespace synaps::capture
