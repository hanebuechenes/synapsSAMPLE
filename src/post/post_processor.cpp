#include "post/post_processor.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace synaps::post {
namespace {

struct WavData {
    int sample_rate = 48000;
    int channels = 2;
    int bit_depth = 24;
    std::vector<float> samples;
};

struct LevelStats {
    double peak_dbfs = -120.0;
    double rms_dbfs = -120.0;
    bool clipped = false;
};

uint16_t read_u16_le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void write_u16_le(std::ostream& os, uint16_t v) {
    uint8_t b[2] = {static_cast<uint8_t>(v & 0xFFu), static_cast<uint8_t>((v >> 8) & 0xFFu)};
    os.write(reinterpret_cast<const char*>(b), 2);
}

void write_u32_le(std::ostream& os, uint32_t v) {
    uint8_t b[4] = {
        static_cast<uint8_t>(v & 0xFFu),
        static_cast<uint8_t>((v >> 8) & 0xFFu),
        static_cast<uint8_t>((v >> 16) & 0xFFu),
        static_cast<uint8_t>((v >> 24) & 0xFFu)
    };
    os.write(reinterpret_cast<const char*>(b), 4);
}

WavData read_wav_file(const fs::path& wav_path) {
    std::ifstream ifs(wav_path, std::ios::binary);
    if (!ifs.is_open()) {
        throw std::runtime_error("Kann WAV nicht lesen: " + wav_path.string());
    }

    char riff[4] = {0};
    ifs.read(riff, 4);
    if (std::string(riff, 4) != "RIFF") {
        throw std::runtime_error("Ungueltige WAV-Datei (kein RIFF): " + wav_path.string());
    }
    uint8_t u4[4];
    ifs.read(reinterpret_cast<char*>(u4), 4);
    char wave[4] = {0};
    ifs.read(wave, 4);
    if (std::string(wave, 4) != "WAVE") {
        throw std::runtime_error("Ungueltige WAV-Datei (kein WAVE): " + wav_path.string());
    }

    uint16_t audio_format = 0;
    uint16_t num_channels = 0;
    uint32_t sample_rate = 0;
    uint16_t bits_per_sample = 0;
    std::vector<uint8_t> raw_pcm;

    while (ifs) {
        char chunk_id[4] = {0};
        ifs.read(chunk_id, 4);
        if (ifs.gcount() < 4) {
            break;
        }
        ifs.read(reinterpret_cast<char*>(u4), 4);
        if (ifs.gcount() < 4) {
            break;
        }
        const uint32_t chunk_size = read_u32_le(u4);
        const std::string id_str(chunk_id, 4);

        if (id_str == "fmt ") {
            std::vector<uint8_t> fmt_buf(chunk_size);
            ifs.read(reinterpret_cast<char*>(fmt_buf.data()), chunk_size);
            if (fmt_buf.size() < 16) {
                throw std::runtime_error("fmt-Chunk zu kurz in: " + wav_path.string());
            }
            audio_format = read_u16_le(&fmt_buf[0]);
            num_channels = read_u16_le(&fmt_buf[2]);
            sample_rate = read_u32_le(&fmt_buf[4]);
            bits_per_sample = read_u16_le(&fmt_buf[14]);
        } else if (id_str == "data") {
            raw_pcm.resize(chunk_size);
            ifs.read(reinterpret_cast<char*>(raw_pcm.data()), chunk_size);
            break;
        } else {
            ifs.seekg(chunk_size, std::ios::cur);
        }
    }

    if (num_channels == 0 || sample_rate == 0 || (audio_format != 1 && audio_format != 3)) {
        throw std::runtime_error("Nicht unterstuetztes WAV-Format in: " + wav_path.string());
    }

    WavData out;
    out.sample_rate = static_cast<int>(sample_rate);
    out.channels = static_cast<int>(num_channels);
    out.bit_depth = static_cast<int>(bits_per_sample);

    if (audio_format == 1 && bits_per_sample == 16) {
        const size_t n = raw_pcm.size() / 2;
        out.samples.resize(n);
        for (size_t i = 0; i < n; ++i) {
            const int16_t s = static_cast<int16_t>(read_u16_le(&raw_pcm[i * 2]));
            out.samples[i] = static_cast<float>(s) / 32768.0f;
        }
    } else if (audio_format == 1 && bits_per_sample == 24) {
        const size_t n = raw_pcm.size() / 3;
        out.samples.resize(n);
        for (size_t i = 0; i < n; ++i) {
            int32_t v = static_cast<int32_t>(raw_pcm[i * 3]) |
                        (static_cast<int32_t>(raw_pcm[i * 3 + 1]) << 8) |
                        (static_cast<int32_t>(raw_pcm[i * 3 + 2]) << 16);
            if (v & 0x800000) {
                v |= ~0xFFFFFF;
            }
            out.samples[i] = static_cast<float>(static_cast<double>(v) / 8388608.0);
        }
    } else if (audio_format == 3 && bits_per_sample == 32) {
        const size_t n = raw_pcm.size() / 4;
        out.samples.resize(n);
        for (size_t i = 0; i < n; ++i) {
            uint32_t bits = read_u32_le(&raw_pcm[i * 4]);
            float f = 0.0f;
            std::memcpy(&f, &bits, sizeof(f));
            out.samples[i] = f;
        }
    } else {
        throw std::runtime_error("Nicht unterstuetzte Bit-Tiefe in: " + wav_path.string());
    }

    return out;
}

void write_wav_out(const fs::path& wav_path,
                   const std::vector<float>& interleaved,
                   int sample_rate,
                   int channels,
                   int bit_depth) {
    if (bit_depth != 24 && bit_depth != 32) {
        throw std::runtime_error("Post-Output bit_depth muss 24 oder 32 sein.");
    }
    const uint16_t audio_format = (bit_depth == 32) ? 3u : 1u;
    const uint16_t num_channels = static_cast<uint16_t>(channels);
    const uint32_t sr = static_cast<uint32_t>(sample_rate);
    const uint16_t bits_per_sample = static_cast<uint16_t>(bit_depth);
    const uint16_t block_align = static_cast<uint16_t>(num_channels * (bits_per_sample / 8u));
    const uint32_t byte_rate = sr * block_align;
    const uint32_t data_bytes = static_cast<uint32_t>(interleaved.size() * (bits_per_sample / 8u));
    const uint32_t fmt_chunk_size = 16u;
    const uint32_t riff_chunk_size = 4u + (8u + fmt_chunk_size) + (8u + data_bytes);

    std::ofstream ofs(wav_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        throw std::runtime_error("Kann Ziel-WAV nicht schreiben: " + wav_path.string());
    }

    ofs.write("RIFF", 4);
    write_u32_le(ofs, riff_chunk_size);
    ofs.write("WAVE", 4);

    ofs.write("fmt ", 4);
    write_u32_le(ofs, fmt_chunk_size);
    write_u16_le(ofs, audio_format);
    write_u16_le(ofs, num_channels);
    write_u32_le(ofs, sr);
    write_u32_le(ofs, byte_rate);
    write_u16_le(ofs, block_align);
    write_u16_le(ofs, bits_per_sample);

    ofs.write("data", 4);
    write_u32_le(ofs, data_bytes);

    if (bit_depth == 32) {
        for (float s : interleaved) {
            uint32_t bits = 0;
            std::memcpy(&bits, &s, sizeof(bits));
            write_u32_le(ofs, bits);
        }
    } else {
        for (float s : interleaved) {
            const double clamped = std::clamp(static_cast<double>(s), -1.0, 1.0);
            const double scaled = (clamped < 0.0) ? (clamped * 8388608.0) : (clamped * 8388607.0);
            int32_t val = static_cast<int32_t>(std::llround(scaled));
            val = std::clamp(val, -8388608, 8388607);
            const uint32_t u = static_cast<uint32_t>(val);
            uint8_t b[3] = {
                static_cast<uint8_t>(u & 0xFFu),
                static_cast<uint8_t>((u >> 8) & 0xFFu),
                static_cast<uint8_t>((u >> 16) & 0xFFu)
            };
            ofs.write(reinterpret_cast<const char*>(b), 3);
        }
    }
    ofs.flush();
}

LevelStats measure_levels(const std::vector<float>& samples) {
    double max_abs = 0.0;
    double sum_sq = 0.0;
    for (float s : samples) {
        const double a = std::abs(static_cast<double>(s));
        if (a > max_abs) {
            max_abs = a;
        }
        sum_sq += a * a;
    }
    const double rms = samples.empty() ? 0.0 : std::sqrt(sum_sq / static_cast<double>(samples.size()));
    constexpr double kFloor = 1e-12;
    return LevelStats{
        .peak_dbfs = std::round((20.0 * std::log10(std::max(max_abs, kFloor))) * 100.0) / 100.0,
        .rms_dbfs = std::round((20.0 * std::log10(std::max(rms, kFloor))) * 100.0) / 100.0,
        .clipped = (max_abs >= 0.9999)
    };
}

void remove_dc(std::vector<float>& samples, int channels) {
    if (samples.empty() || channels <= 0) {
        return;
    }
    const size_t num_frames = samples.size() / static_cast<size_t>(channels);
    if (num_frames == 0) {
        return;
    }
    for (int c = 0; c < channels; ++c) {
        double sum = 0.0;
        for (size_t f = 0; f < num_frames; ++f) {
            sum += static_cast<double>(samples[f * static_cast<size_t>(channels) + static_cast<size_t>(c)]);
        }
        const float mean = static_cast<float>(sum / static_cast<double>(num_frames));
        for (size_t f = 0; f < num_frames; ++f) {
            samples[f * static_cast<size_t>(channels) + static_cast<size_t>(c)] -= mean;
        }
    }
}

void apply_fades(std::vector<float>& samples, int sample_rate, int channels, double in_ms, double out_ms) {
    const int total_frames = static_cast<int>(samples.size()) / std::max(1, channels);
    if (total_frames <= 0) {
        return;
    }
    const int in_frames = std::min(total_frames, static_cast<int>(std::llround((in_ms / 1000.0) * sample_rate)));
    const int out_frames = std::min(total_frames, static_cast<int>(std::llround((out_ms / 1000.0) * sample_rate)));

    for (int f = 0; f < in_frames; ++f) {
        const float g = static_cast<float>(static_cast<double>(f) / static_cast<double>(std::max(1, in_frames)));
        for (int c = 0; c < channels; ++c) {
            samples[static_cast<size_t>(f) * static_cast<size_t>(channels) + static_cast<size_t>(c)] *= g;
        }
    }

    for (int i = 0; i < out_frames; ++i) {
        const int f = total_frames - 1 - i;
        if (f < 0) {
            break;
        }
        const float g = static_cast<float>(static_cast<double>(i) / static_cast<double>(std::max(1, out_frames)));
        for (int c = 0; c < channels; ++c) {
            samples[static_cast<size_t>(f) * static_cast<size_t>(channels) + static_cast<size_t>(c)] *= g;
        }
    }
}

} // namespace

int run_post_process(const std::string& raw_run_dir_str,
                     const std::string& proc_cfg_path_str,
                     std::string (*now_iso_fn)()) {
    const fs::path raw_dir(raw_run_dir_str);
    const fs::path manifest_path = raw_dir / "manifest.jsonl";
    if (!fs::exists(manifest_path)) {
        throw std::runtime_error("manifest.jsonl nicht gefunden in: " + raw_dir.string());
    }

    json proc_cfg;
    {
        std::ifstream ifs(proc_cfg_path_str);
        if (!ifs.is_open()) {
            throw std::runtime_error("Kann proc_cfg nicht oeffnen: " + proc_cfg_path_str);
        }
        ifs >> proc_cfg;
    }

    const std::string proc_id = proc_cfg.value("proc_id", std::string("p01"));
    const fs::path proc_root = proc_cfg.value("output_root", std::string("./02_processed"));
    const std::string run_name = raw_dir.filename().string();
    const fs::path out_dir = proc_root / (run_name + "_" + proc_id);
    fs::create_directories(out_dir / "wav");

    {
        std::ofstream ofs(out_dir / "proc_config.json");
        ofs << proc_cfg.dump(2) << '\n';
    }

    const bool skip_raw_rejected = proc_cfg.value("skip_raw_rejected", true);
    const double thresh_dbfs = proc_cfg.contains("trim") ? proc_cfg["trim"].value("silence_threshold_dbfs", -55.0) : -55.0;
    const double pre_attack_ms = proc_cfg.contains("trim") ? proc_cfg["trim"].value("pre_attack_ms", 2.0) : 2.0;
    const double post_tail_ms = proc_cfg.contains("trim") ? proc_cfg["trim"].value("post_tail_ms", 15.0) : 15.0;
    const double fade_in_ms = proc_cfg.contains("fades") ? proc_cfg["fades"].value("in_ms", 1.5) : 1.5;
    const double fade_out_ms = proc_cfg.contains("fades") ? proc_cfg["fades"].value("out_ms", 8.0) : 8.0;
    const std::string norm_mode = proc_cfg.contains("normalization") ? proc_cfg["normalization"].value("mode", std::string("peak")) : std::string("peak");
    const double target_peak_dbfs = proc_cfg.contains("normalization") ? proc_cfg["normalization"].value("target_peak_dbfs", -1.0) : -1.0;
    const double target_rms_dbfs = proc_cfg.contains("normalization") ? proc_cfg["normalization"].value("target_rms_dbfs", -14.0) : -14.0;
    const double max_peak_dbfs = proc_cfg.contains("normalization") ? proc_cfg["normalization"].value("max_peak_dbfs", -1.0) : -1.0;
    const double max_rms_gain_db = proc_cfg.contains("normalization") ? proc_cfg["normalization"].value("max_rms_gain_db", 6.0) : 6.0;
    const double max_rms_gain_lin = std::pow(10.0, max_rms_gain_db / 20.0);
    const bool oneshot_peak_fallback = proc_cfg.contains("normalization") ? proc_cfg["normalization"].value("oneshot_peak_fallback", true) : true;

    const double thresh_lin = std::pow(10.0, thresh_dbfs / 20.0);

    std::ifstream m_ifs(manifest_path);
    std::ofstream p_ofs(out_dir / "manifest_proc.jsonl", std::ios::out | std::ios::trunc);

    std::string line;
    while (std::getline(m_ifs, line)) {
        if (line.empty()) {
            continue;
        }
        const json entry = json::parse(line);
        const std::string sample_id = entry.value("sample_id", std::string("item"));
        const std::string raw_status = entry.value("status", std::string("keep"));

        if (raw_status == "reject" && skip_raw_rejected) {
            json rec = {
                {"proc_sample_id", sample_id + "_" + proc_id},
                {"source_sample_id", sample_id},
                {"file", nullptr},
                {"status", "reject"},
                {"reasons", {"raw_rejected"}},
                {"processed_at_utc", now_iso_fn()}
            };
            p_ofs << rec.dump() << '\n';
            continue;
        }

        const fs::path src_wav = raw_dir / entry.at("file").get<std::string>();
        WavData wav = read_wav_file(src_wav);
        remove_dc(wav.samples, wav.channels);

        const int total_frames = static_cast<int>(wav.samples.size()) / std::max(1, wav.channels);
        int first_active = 0;
        int last_active = total_frames - 1;

        for (int f = 0; f < total_frames; ++f) {
            double peak_f = 0.0;
            for (int c = 0; c < wav.channels; ++c) {
                peak_f = std::max(peak_f, std::abs(static_cast<double>(wav.samples[static_cast<size_t>(f) * wav.channels + c])));
            }
            if (peak_f >= thresh_lin) {
                first_active = f;
                break;
            }
        }

        for (int f = total_frames - 1; f >= 0; --f) {
            double peak_f = 0.0;
            for (int c = 0; c < wav.channels; ++c) {
                peak_f = std::max(peak_f, std::abs(static_cast<double>(wav.samples[static_cast<size_t>(f) * wav.channels + c])));
            }
            if (peak_f >= thresh_lin) {
                last_active = f;
                break;
            }
        }

        const int pre_frames = static_cast<int>(std::llround((pre_attack_ms / 1000.0) * wav.sample_rate));
        const int post_frames = static_cast<int>(std::llround((post_tail_ms / 1000.0) * wav.sample_rate));
        const int start_frame = std::clamp(first_active - pre_frames, 0, std::max(0, total_frames - 1));
        const int end_frame = std::clamp(last_active + post_frames, start_frame + 1, total_frames);

        std::vector<float> trimmed(static_cast<size_t>(end_frame - start_frame) * static_cast<size_t>(wav.channels));
        for (int f = start_frame; f < end_frame; ++f) {
            for (int c = 0; c < wav.channels; ++c) {
                trimmed[static_cast<size_t>(f - start_frame) * wav.channels + c] =
                    wav.samples[static_cast<size_t>(f) * wav.channels + c];
            }
        }

        const LevelStats before_stats = measure_levels(trimmed);
        apply_fades(trimmed, wav.sample_rate, wav.channels, fade_in_ms, fade_out_ms);

        if (norm_mode == "peak") {
            double max_abs = 0.0;
            for (float s : trimmed) {
                max_abs = std::max(max_abs, std::abs(static_cast<double>(s)));
            }
            if (max_abs > 1e-12) {
                const double target_lin = std::pow(10.0, target_peak_dbfs / 20.0);
                const float gain = static_cast<float>(target_lin / max_abs);
                for (float& s : trimmed) {
                    s *= gain;
                }
            }
        } else if (norm_mode == "rms") {
            double sum_sq = 0.0;
            double max_abs = 0.0;
            for (float s : trimmed) {
                const double d = static_cast<double>(s);
                sum_sq += d * d;
                max_abs = std::max(max_abs, std::abs(d));
            }
            const double rms = trimmed.empty() ? 0.0 : std::sqrt(sum_sq / static_cast<double>(trimmed.size()));
            const bool is_oneshot = oneshot_peak_fallback && (sample_id.find("_dt_") != std::string::npos);
            if (is_oneshot && max_abs > 1e-12) {
                const double peak_target_lin = std::pow(10.0, target_peak_dbfs / 20.0);
                const float fgain = static_cast<float>(peak_target_lin / max_abs);
                for (float& s : trimmed) {
                    s *= fgain;
                }
            } else if (rms > 1e-12 && max_abs > 1e-12) {
                const double target_rms_lin = std::pow(10.0, target_rms_dbfs / 20.0);
                const double ceiling_lin = std::pow(10.0, max_peak_dbfs / 20.0);
                double gain = std::min(target_rms_lin / rms, max_rms_gain_lin);
                if (max_abs * gain > ceiling_lin) {
                    gain = ceiling_lin / max_abs;
                }
                const float fgain = static_cast<float>(gain);
                for (float& s : trimmed) {
                    s *= fgain;
                }
            }
        }

        const LevelStats after_stats = measure_levels(trimmed);
        const int out_sr = proc_cfg.contains("audio") ? proc_cfg["audio"].value("sample_rate", wav.sample_rate) : wav.sample_rate;
        const int out_ch = proc_cfg.contains("audio") ? proc_cfg["audio"].value("channels", wav.channels) : wav.channels;
        const int out_bits = proc_cfg.contains("audio") ? proc_cfg["audio"].value("bit_depth", wav.bit_depth) : wav.bit_depth;

        const std::string out_name = sample_id + "_" + proc_id + ".wav";
        const std::string out_rel = "wav/" + out_name;
        write_wav_out(out_dir / out_rel, trimmed, out_sr, out_ch, out_bits);

        std::vector<std::string> reasons;
        std::string status = "keep";
        if (after_stats.clipped) {
            status = "warn";
            reasons.push_back("clipped_after_norm");
        }
        if (after_stats.peak_dbfs < -55.0) {
            status = "reject";
            reasons.push_back("low_signal");
        }

        json rec = {
            {"proc_sample_id", sample_id + "_" + proc_id},
            {"source_sample_id", sample_id},
            {"file", out_rel},
            {"status", status},
            {"reasons", reasons},
            {"trim_frames", {{"start", start_frame}, {"end", end_frame}}},
            {"metrics_before", {{"peak_dbfs", before_stats.peak_dbfs}, {"rms_dbfs", before_stats.rms_dbfs}}},
            {"metrics_after", {{"peak_dbfs", after_stats.peak_dbfs}, {"rms_dbfs", after_stats.rms_dbfs}}},
            {"processed_at_utc", now_iso_fn()}
        };
        p_ofs << rec.dump() << '\n';
    }

    p_ofs.flush();
    return 0;
}

} // namespace synaps::post
