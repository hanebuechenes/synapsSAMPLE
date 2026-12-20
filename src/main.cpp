#include "export/key_range_utils.hpp"
#include "audio/voices_and_mods.hpp"
#include "post/post_processor.hpp"
#include "export/exporter.hpp"
#include "audio/synapsdsp_bridge.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::atomic<bool> g_stop_requested{false};

void handle_signal(int /*sig*/) {
    g_stop_requested.store(true, std::memory_order_relaxed);
}

std::string utc_now_iso() {
    using clock = std::chrono::system_clock;
    const auto now = clock::now();
    const auto time_t_val = clock::to_time_t(now);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) %
                    1000;

    std::tm tm_utc{};
#if defined(_WIN32)
    gmtime_s(&tm_utc, &time_t_val);
#else
    gmtime_r(&time_t_val, &tm_utc);
#endif

    std::ostringstream oss;
    oss << std::put_time(&tm_utc, "%Y-%m-%dT%H:%M:%S")
        << '.' << std::setw(3) << std::setfill('0') << ms.count() << 'Z';
    return oss.str();
}

std::string format_index_id(const std::string& run_id, int index) {
    std::ostringstream oss;
    oss << run_id << '_' << std::setw(4) << std::setfill('0') << index;
    return oss.str();
}

std::string format_wav_filename(const std::string& run_id, int index) {
    return format_index_id(run_id, index) + ".wav";
}

json read_json_file(const fs::path& file_path) {
    std::ifstream ifs(file_path, std::ios::in);
    if (!ifs.is_open()) {
        throw std::runtime_error("Kann JSON-Datei nicht oeffnen: " + file_path.string());
    }
    json data;
    ifs >> data;
    return data;
}

void write_json_atomic(const fs::path& target_path, const json& data) {
    const fs::path tmp_path = target_path.string() + ".tmp";
    {
        std::ofstream ofs(tmp_path, std::ios::out | std::ios::trunc);
        if (!ofs.is_open()) {
            throw std::runtime_error("Kann Temp-Datei nicht schreiben: " + tmp_path.string());
        }
        ofs << data.dump(2) << '\n';
        ofs.flush();
        if (!ofs.good()) {
            throw std::runtime_error("Schreibfehler in Temp-Datei: " + tmp_path.string());
        }
    }
    fs::rename(tmp_path, target_path);
}

void append_jsonl_line(const fs::path& jsonl_path, const json& line_obj) {
    std::ofstream ofs(jsonl_path, std::ios::out | std::ios::app);
    if (!ofs.is_open()) {
        throw std::runtime_error("Kann JSONL-Datei nicht oeffnen: " + jsonl_path.string());
    }
    ofs << line_obj.dump() << '\n';
    ofs.flush();
    if (!ofs.good()) {
        throw std::runtime_error("Schreibfehler in JSONL-Datei: " + jsonl_path.string());
    }
}

void log_message(const fs::path& log_path, const std::string& level, const std::string& msg) {
    std::ofstream ofs(log_path, std::ios::out | std::ios::app);
    if (ofs.is_open()) {
        ofs << '[' << utc_now_iso() << "] [" << level << "] " << msg << '\n';
        ofs.flush();
    }
}

void emit_event(const fs::path& run_dir, const std::string& event_type, const json& payload) {
    json ev = payload;
    ev["ts_utc"] = utc_now_iso();
    ev["event"] = event_type;
    append_jsonl_line(run_dir / "events.jsonl", ev);
}

void write_u16_le(std::ostream& os, uint16_t v) {
    uint8_t b[2] = {
        static_cast<uint8_t>(v & 0xFFu),
        static_cast<uint8_t>((v >> 8) & 0xFFu)
    };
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

void write_wav_file(const fs::path& wav_path,
                    const std::vector<float>& interleaved_samples,
                    int sample_rate,
                    int channels,
                    int bit_depth) {
    if (channels <= 0 || sample_rate <= 0) {
        throw std::runtime_error("Ungueltige Audio-Parameter (sample_rate/channels).");
    }
    if (bit_depth != 24 && bit_depth != 32) {
        throw std::runtime_error("Unterstuetzte bit_depth aktuell: 24 oder 32.");
    }

    const uint16_t audio_format = (bit_depth == 32) ? 3u : 1u;
    const uint16_t num_channels = static_cast<uint16_t>(channels);
    const uint32_t sr = static_cast<uint32_t>(sample_rate);
    const uint16_t bits_per_sample = static_cast<uint16_t>(bit_depth);
    const uint16_t block_align = static_cast<uint16_t>(num_channels * (bits_per_sample / 8u));
    const uint32_t byte_rate = sr * block_align;

    const uint32_t data_bytes = static_cast<uint32_t>(interleaved_samples.size() * (bits_per_sample / 8u));
    const uint32_t fmt_chunk_size = 16u;
    const uint32_t riff_chunk_size = 4u + (8u + fmt_chunk_size) + (8u + data_bytes);

    std::ofstream ofs(wav_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        throw std::runtime_error("Kann WAV-Datei nicht schreiben: " + wav_path.string());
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
        for (float s : interleaved_samples) {
            uint32_t bits = 0;
            std::memcpy(&bits, &s, sizeof(bits));
            write_u32_le(ofs, bits);
        }
    } else {
        for (float s : interleaved_samples) {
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
    if (!ofs.good()) {
        throw std::runtime_error("Schreibfehler beim WAV-Export: " + wav_path.string());
    }
}

struct AudioMetrics {
    double peak_dbfs;
    double rms_dbfs;
    bool clipped;
};

AudioMetrics analyze_audio(const std::vector<float>& samples) {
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
    const bool clipped = (max_abs >= 0.9999);

    constexpr double kFloor = 1e-12;
    const double peak_dbfs = 20.0 * std::log10(std::max(max_abs, kFloor));
    const double rms_dbfs = 20.0 * std::log10(std::max(rms, kFloor));

    return AudioMetrics{
        .peak_dbfs = std::round(peak_dbfs * 100.0) / 100.0,
        .rms_dbfs = std::round(rms_dbfs * 100.0) / 100.0,
        .clipped = clipped
    };
}

namespace {

inline json load_json_if_exists(const std::filesystem::path& path) {
    if (path.empty() || !std::filesystem::exists(path)) {
        return json::object();
    }
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        return json::object();
    }
    json j;
    ifs >> j;
    return j;
}

inline std::filesystem::path resolve_dsp_preset_path(const std::string& module_name,
                                                     const std::string& preset_ref) {
    namespace fs = std::filesystem;
    if (preset_ref.empty()) {
        return {};
    }
    fs::path p(preset_ref);
    if (p.is_absolute() && fs::exists(p)) {
        return p;
    }
    const std::vector<fs::path> roots = {
        "/home/cyrano/data/cloud.local.lan/3CODE/apps/synapsDSP/modules",
        "../synapsDSP/modules",
        "./modules"
    };
    for (const auto& root : roots) {
        fs::path pdir = root / (module_name + ".synapsdsp") / "presets";
        fs::path cand = pdir / preset_ref;
        if (fs::exists(cand)) {
            return cand;
        }
        if (cand.extension() != ".json") {
            fs::path cand_json = pdir / (preset_ref + ".json");
            if (fs::exists(cand_json)) {
                return cand_json;
            }
        }
    }
    return p;
}

inline json collect_dsp_params(const json& cfg, const std::string& module_name) {
    json merged = json::object();
    for (const char* key : {"dsp_preset_json", "preset_json", "preset"}) {
        if (cfg.contains(key) && cfg[key].is_string()) {
            const auto preset_path = resolve_dsp_preset_path(module_name, cfg[key].get<std::string>());
            const json preset_json = load_json_if_exists(preset_path);
            if (preset_json.contains("params") && preset_json["params"].is_object()) {
                for (auto it = preset_json["params"].begin(); it != preset_json["params"].end(); ++it) {
                    merged[it.key()] = it.value();
                }
            }
        }
    }
    if (cfg.contains("params") && cfg["params"].is_object()) {
        for (auto it = cfg["params"].begin(); it != cfg["params"].end(); ++it) {
            merged[it.key()] = it.value();
        }
    }
    const std::pair<const char*, const char*> aliases[] = {
        {"pitch", "freq"},
        {"cutoff", "freq"},
        {"drive", "coupling"},
        {"decay", "space"},
        {"mix", "space"},
    };
    for (const auto& [src_k, dst_k] : aliases) {
        if (merged.contains(src_k) && merged[src_k].is_number() && !merged.contains(dst_k)) {
            merged[dst_k] = merged[src_k];
        }
    }
    return merged;
}

inline std::vector<float> render_synapsdsp_generator(const json& job,
                                                       uint64_t seed,
                                                       int sample_rate,
                                                       int channels,
                                                       int block_size,
                                                       double duration_sec) {
    std::string mod_name = "spacedrone";
    if (job.contains("voice_params") && job["voice_params"].is_object() &&
        job["voice_params"].contains("module") && job["voice_params"]["module"].is_string() &&
        !job["voice_params"]["module"].get<std::string>().empty()) {
        mod_name = job["voice_params"]["module"].get<std::string>();
    } else if (job.contains("dsp_module") && job["dsp_module"].is_string() &&
               !job["dsp_module"].get<std::string>().empty()) {
        mod_name = job["dsp_module"].get<std::string>();
    } else if (job.contains("dsp_so_path") && job["dsp_so_path"].is_string() &&
               !job["dsp_so_path"].get<std::string>().empty()) {
        mod_name = job["dsp_so_path"].get<std::string>();
    }
    synaps::audio::detail::DspInstance inst(mod_name, sample_rate, block_size);
    inst.reset(seed);
    json param_src = job;
    if (job.contains("voice_params") && job["voice_params"].is_object()) {
        for (auto it = job["voice_params"].begin(); it != job["voice_params"].end(); ++it) {
            param_src[it.key()] = it.value();
        }
    }
    json merged = collect_dsp_params(param_src, mod_name);
    if (job.contains("voice_params") && job["voice_params"].is_object()) {
        for (auto it = job["voice_params"].begin(); it != job["voice_params"].end(); ++it) {
            if (it.key() != "duration_sec") {
                merged[it.key()] = it.value();
            }
        }
    }
    inst.apply_params(merged);

    const int total_frames = std::max(1, static_cast<int>(std::llround(duration_sec * sample_rate)));
    std::vector<float> out(static_cast<size_t>(total_frames) * static_cast<size_t>(channels), 0.0f);

    std::vector<float> out_l(static_cast<size_t>(block_size), 0.0f);
    std::vector<float> out_r(static_cast<size_t>(block_size), 0.0f);
    float* out_ptrs[2] = {out_l.data(), out_r.data()};

    int offset = 0;
    while (offset < total_frames) {
        const int n = std::min(block_size, total_frames - offset);
        std::fill(out_l.begin(), out_l.end(), 0.0f);
        std::fill(out_r.begin(), out_r.end(), 0.0f);
        synaps::audio::synaps_dsp_event_t ev{};
        const synaps::audio::synaps_dsp_event_t* ev_ptr = nullptr;
        uint32_t ev_cnt = 0;
        if (offset == 0 && (mod_name.find("kick") != std::string::npos ||
                            mod_name.find("snare") != std::string::npos ||
                            mod_name.find("hat") != std::string::npos ||
                            mod_name.find("perc") != std::string::npos)) {
            ev.sample_offset = 0;
            ev.type = synaps::audio::SYNAPS_DSP_EVENT_NOTE_ON;
            ev.channel = 0;
            ev.data1 = 36;
            ev.data2 = 100;
            ev.value = 1.0f;
            ev_ptr = &ev;
            ev_cnt = 1;
        }
        inst.process_block(nullptr, out_ptrs, static_cast<uint32_t>(n),
                           static_cast<double>(sample_rate), ev_ptr, ev_cnt);
        for (int i = 0; i < n; ++i) {
            const size_t base = static_cast<size_t>(offset + i) * static_cast<size_t>(channels);
            out[base] = out_l[static_cast<size_t>(i)];
            if (channels > 1) {
                out[base + 1] = out_r[static_cast<size_t>(i)];
            }
        }
        offset += n;
    }
    return out;
}

inline void apply_synapsdsp_chain_block(const std::string& mod_name,
                                      const json& m_params,
                                      uint64_t seed,
                                      int sample_rate,
                                      int channels,
                                      int block_size,
                                      std::vector<float>& interleaved) {
    const std::string target_mod = m_params.value("module", mod_name);
    synaps::audio::detail::DspInstance inst(target_mod, sample_rate, block_size);
    inst.reset(seed);
    inst.apply_params(collect_dsp_params(m_params, target_mod));

    const int total_frames = static_cast<int>(interleaved.size() / static_cast<size_t>(std::max(1, channels)));
    std::vector<float> in_l(static_cast<size_t>(block_size), 0.0f);
    std::vector<float> in_r(static_cast<size_t>(block_size), 0.0f);
    const float* in_ptrs[2] = {in_l.data(), in_r.data()};

    std::vector<float> out_l(static_cast<size_t>(block_size), 0.0f);
    std::vector<float> out_r(static_cast<size_t>(block_size), 0.0f);
    float* out_ptrs[2] = {out_l.data(), out_r.data()};

    int offset = 0;
    while (offset < total_frames) {
        const int n = std::min(block_size, total_frames - offset);
        for (int i = 0; i < n; ++i) {
            const size_t base = static_cast<size_t>(offset + i) * static_cast<size_t>(channels);
            in_l[static_cast<size_t>(i)] = interleaved[base];
            in_r[static_cast<size_t>(i)] = (channels > 1) ? interleaved[base + 1] : interleaved[base];
        }
        std::fill(out_l.begin(), out_l.end(), 0.0f);
        std::fill(out_r.begin(), out_r.end(), 0.0f);
        inst.process_block(in_ptrs, out_ptrs, static_cast<uint32_t>(n),
                           static_cast<double>(sample_rate));
        for (int i = 0; i < n; ++i) {
            const size_t base = static_cast<size_t>(offset + i) * static_cast<size_t>(channels);
            interleaved[base] = out_l[static_cast<size_t>(i)];
            if (channels > 1) {
                interleaved[base + 1] = out_r[static_cast<size_t>(i)];
            }
        }
        offset += n;
    }
}

} // namespace

std::vector<float> render_with_chain(const json& job,
                                     uint64_t seed,
                                     int index,
                                     int sample_rate,
                                     int channels,
                                     int block_size) {
    const std::string voice_id = job.value("voice_id", std::string("kick_synth_voice"));
    const json voice_params = job.contains("voice_params") && job["voice_params"].is_object()
                                  ? job["voice_params"]
                                  : json::object();

    const double duration_sec = voice_params.value("duration_sec", (voice_id == "air_wind_voice") ? 1.2 : 0.35);
    double tail_sec = 0.0;

    synaps::audio::RenderContext ctx{
        .sample_rate = sample_rate,
        .channels = channels,
        .block_size = std::max(16, block_size),
        .seed = seed,
        .item_index = index
    };

    const bool use_dsp_generator = (voice_id == "synapsdsp_module" || voice_id == "synapsdsp_voice") ||
                                   (job.contains("dsp_module") && job["dsp_module"].is_string()) ||
                                   (job.contains("dsp_so_path") && job["dsp_so_path"].is_string());
    if (use_dsp_generator) {
        std::vector<float> full_out = render_synapsdsp_generator(
            job, seed, sample_rate, channels, std::max(16, block_size), duration_sec);
        if (job.contains("modifiers") && job["modifiers"].is_array()) {
            for (const auto& m_cfg : job["modifiers"]) {
                if (!m_cfg.is_object() || !m_cfg.contains("id") || !m_cfg["id"].is_string()) continue;
                const std::string mid = m_cfg["id"].get<std::string>();
                const json m_params = (m_cfg.contains("params") && m_cfg["params"].is_object())
                                          ? m_cfg["params"] : json::object();
                if (mid == "synapsdsp_chain" || m_params.contains("module")) {
                    apply_synapsdsp_chain_block(mid, m_params, seed, sample_rate, channels,
                                                std::max(16, block_size), full_out);
                }
            }
        }
        return full_out;
    }
    auto voice = synaps::audio::make_voice(voice_id);
    voice->prepare(ctx, voice_params);
    voice->reset(seed);

    struct ModEntry {
        std::string id;
        json params;
        std::unique_ptr<synaps::audio::IModifier> instance;
    };
    std::vector<ModEntry> chain;

    if (job.contains("modifiers") && job["modifiers"].is_array()) {
        for (const auto& m_cfg : job["modifiers"]) {
            if (!m_cfg.is_object() || !m_cfg.contains("id") || !m_cfg["id"].is_string()) {
                continue;
            }
            const std::string mid = m_cfg["id"].get<std::string>();
            const json m_params = (m_cfg.contains("params") && m_cfg["params"].is_object())
                                      ? m_cfg["params"]
                                      : json::object();

            if (mid == "delay_modifier") {
                const double d_ms = std::clamp(m_params.value("delay_ms", 180.0), 1.0, 2000.0);
                const double fb = std::clamp(m_params.value("feedback", 0.35), 0.0, 0.95);
                const double dw = std::clamp(m_params.value("dry_wet", 0.35), 0.0, 1.0);
                if (dw > 0.0) {
                    const int repeats = (fb > 0.05) ? static_cast<int>(std::ceil(std::log(0.001) / std::log(fb))) : 1;
                    const double d_tail = std::min(4.0, (d_ms / 1000.0) * std::clamp(repeats, 1, 16));
                    tail_sec = std::max(tail_sec, d_tail);
                }
            }

            auto mod_inst = synaps::audio::make_modifier(mid);
            if (!mod_inst) {
                continue;
            }
            mod_inst->prepare(ctx, m_params);
            mod_inst->reset(seed);
            chain.push_back(ModEntry{mid, m_params, std::move(mod_inst)});
        }
    } else if (job.contains("modifier_params") && job["modifier_params"].is_object()) {
        auto mod_inst = synaps::audio::make_modifier("drive_modifier");
        mod_inst->prepare(ctx, job["modifier_params"]);
        mod_inst->reset(seed);
        chain.push_back(ModEntry{"drive_modifier", job["modifier_params"], std::move(mod_inst)});
    }

    const int total_frames = std::max(1, static_cast<int>(std::llround((duration_sec + tail_sec) * sample_rate)));

    std::vector<float> full_out;
    full_out.reserve(static_cast<size_t>(total_frames) * static_cast<size_t>(channels));
    std::vector<float> block_buf;

    int rendered_frames = 0;
    while (rendered_frames < total_frames) {
        const int cur_block = std::min(ctx.block_size, total_frames - rendered_frames);
        voice->render_interleaved(block_buf, cur_block);
        for (auto& m : chain) {
            m.instance->process_interleaved(block_buf, cur_block);
        }
        full_out.insert(full_out.end(), block_buf.begin(), block_buf.end());
        rendered_frames += cur_block;
    }

    return full_out;
}
uint64_t splitmix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

uint64_t compute_effective_seed(const json& job, int index) {
    const uint64_t base_seed = job.value("seed", static_cast<uint64_t>(1));
    const std::string mode = job.value("seed_mode", std::string("per_step"));
    if (mode == "fixed") {
        return base_seed;
    }
    if (mode == "per_render") {
        return splitmix64(base_seed ^ (static_cast<uint64_t>(index) * 0xd1b54a32d192ed03ULL));
    }
    return base_seed + static_cast<uint64_t>(index);
}

std::vector<json> expand_sweep_values(const json& sweep_obj) {
    std::vector<json> vals;
    if (!sweep_obj.is_object()) {
        return vals;
    }
    if (sweep_obj.contains("values") && sweep_obj["values"].is_array()) {
        for (const auto& v : sweep_obj["values"]) {
            vals.push_back(v);
        }
        return vals;
    }
    if (sweep_obj.contains("start") && sweep_obj.contains("step") && sweep_obj.contains("count")) {
        const int count = std::max(0, sweep_obj.at("count").get<int>());
        const bool is_int = sweep_obj["start"].is_number_integer() && sweep_obj["step"].is_number_integer();
        for (int i = 0; i < count; ++i) {
            if (is_int) {
                const long long s = sweep_obj["start"].get<long long>();
                const long long st = sweep_obj["step"].get<long long>();
                vals.push_back(s + st * static_cast<long long>(i));
            } else {
                const double s = sweep_obj["start"].get<double>();
                const double st = sweep_obj["step"].get<double>();
                vals.push_back(s + st * static_cast<double>(i));
            }
        }
    }
    return vals;
}

int resolve_total_items(const json& job) {
    if (job.contains("sweep") && job["sweep"].is_object()) {
        const auto vals = expand_sweep_values(job["sweep"]);
        if (!vals.empty()) {
            return static_cast<int>(vals.size());
        }
    }
    return job.at("item_count").get<int>();
}

void apply_sweep_to_job(json& item_job, int index) {
    if (!item_job.contains("sweep") || !item_job["sweep"].is_object()) {
        return;
    }
    const json& sw = item_job["sweep"];
    const auto vals = expand_sweep_values(sw);
    if (vals.empty() || index < 0 || index >= static_cast<int>(vals.size())) {
        return;
    }
    const std::string target = sw.value("target", std::string("voice_params.start_freq_hz"));
    const json& val = vals[static_cast<size_t>(index)];

    if (target.rfind("voice_params.", 0) == 0) {
        const std::string key = target.substr(std::string("voice_params.").size());
        if (!item_job.contains("voice_params") || !item_job["voice_params"].is_object()) {
            item_job["voice_params"] = json::object();
        }
        item_job["voice_params"][key] = val;
    } else if (target.rfind("modifier_params.", 0) == 0) {
        const std::string key = target.substr(std::string("modifier_params.").size());
        if (!item_job.contains("modifier_params") || !item_job["modifier_params"].is_object()) {
            item_job["modifier_params"] = json::object();
        }
        item_job["modifier_params"][key] = val;
    } else if (target.rfind("modifiers.", 0) == 0) {
        const std::string rest = target.substr(std::string("modifiers.").size());
        const auto dot = rest.find('.');
        if (dot != std::string::npos && item_job.contains("modifiers") && item_job["modifiers"].is_array()) {
            const std::string idx_str = rest.substr(0, dot);
            if (!idx_str.empty() && std::all_of(idx_str.begin(), idx_str.end(), [](unsigned char c) { return std::isdigit(c); })) {
                const size_t m_idx = static_cast<size_t>(std::stoul(idx_str));
                std::string key = rest.substr(dot + 1);
                if (key.rfind("params.", 0) == 0) {
                    key = key.substr(std::string("params.").size());
                }
                if (!key.empty() && m_idx < item_job["modifiers"].size() && item_job["modifiers"][m_idx].is_object()) {
                    if (!item_job["modifiers"][m_idx].contains("params") || !item_job["modifiers"][m_idx]["params"].is_object()) {
                        item_job["modifiers"][m_idx]["params"] = json::object();
                    }
                    item_job["modifiers"][m_idx]["params"][key] = val;
                }
            }
        }
    }
}

void validate_job(const json& job) {
    if (!job.is_object()) {
        throw std::runtime_error("Job-Config muss ein JSON-Objekt sein.");
    }
    if (!job.contains("run_id") || !job["run_id"].is_string() || job["run_id"].get<std::string>().empty()) {
        throw std::runtime_error("Fehlendes oder ungueltiges Feld: run_id");
    }
    if (!job.contains("item_count") || !job["item_count"].is_number_integer() || job["item_count"].get<int>() <= 0) {
        throw std::runtime_error("Fehlendes oder ungueltiges Feld: item_count (> 0)");
    }
}

json build_initial_state(const std::string& run_id, int total_items) {
    return json{
        {"run_id", run_id},
        {"status", "running"},
        {"pid", static_cast<long long>(::getpid())},
        {"started_at_utc", utc_now_iso()},
        {"updated_at_utc", utc_now_iso()},
        {"total_items", total_items},
        {"completed_count", 0},
        {"last_completed_index", -1},
        {"completed_indices", json::array()},
        {"abort_reason", nullptr}
    };
}

void reconcile_with_manifest(const fs::path& run_dir, json& state) {
    const fs::path manifest_path = run_dir / "manifest.jsonl";
    std::set<int> valid_indices;

    if (fs::exists(manifest_path)) {
        std::ifstream ifs(manifest_path, std::ios::in);
        std::string line;
        while (std::getline(ifs, line)) {
            if (line.empty()) {
                continue;
            }
            try {
                const json rec = json::parse(line);
                if (rec.contains("index") && rec["index"].is_number_integer() &&
                    rec.contains("file") && rec["file"].is_string()) {
                    const int idx = rec["index"].get<int>();
                    const fs::path wav_file = run_dir / rec["file"].get<std::string>();
                    if (idx >= 0 && fs::exists(wav_file) && fs::file_size(wav_file) > 44) {
                        valid_indices.insert(idx);
                    }
                }
            } catch (const std::exception&) {
            }
        }
    }

    const fs::path wav_dir = run_dir / "wav";
    const std::string run_id = state.at("run_id").get<std::string>();
    const int total_items = state.at("total_items").get<int>();
    if (fs::exists(wav_dir)) {
        for (int i = 0; i < total_items; ++i) {
            if (valid_indices.find(i) == valid_indices.end()) {
                const fs::path orphan = wav_dir / format_wav_filename(run_id, i);
                std::error_code ec;
                fs::remove(orphan, ec);
            }
        }
    }

    std::vector<int> sorted_indices(valid_indices.begin(), valid_indices.end());
    state["completed_indices"] = sorted_indices;
    state["completed_count"] = static_cast<int>(sorted_indices.size());
    state["last_completed_index"] = sorted_indices.empty() ? -1 : sorted_indices.back();
}

struct RenderResult {
    std::string sample_id;
    std::string rel_file;
    std::string status;
    std::string reject_reason;
    AudioMetrics metrics;
    uint64_t effective_seed;
};

RenderResult render_item(const json& base_job, const fs::path& run_dir, int index) {
    json job = base_job;
    apply_sweep_to_job(job, index);
    const std::string run_id = job.at("run_id").get<std::string>();
    const uint64_t effective_seed = compute_effective_seed(job, index);

    const int sample_rate = job.contains("audio") ? job["audio"].value("sample_rate", 48000) : 48000;
    const int bit_depth = job.contains("audio") ? job["audio"].value("bit_depth", 24) : 24;
    const int channels = job.contains("audio") ? job["audio"].value("channels", 2) : 2;
    const int block_size = job.contains("audio") ? job["audio"].value("block_size", 256) : 256;

    const auto samples = render_with_chain(job, effective_seed, index, sample_rate, channels, block_size);
    const AudioMetrics metrics = analyze_audio(samples);

    const std::string sample_id = format_index_id(run_id, index);
    const std::string rel_file = "wav/" + format_wav_filename(run_id, index);
    const fs::path full_wav_path = run_dir / rel_file;

    write_wav_file(full_wav_path, samples, sample_rate, channels, bit_depth);

    std::string status = "keep";
    std::string reject_reason;
    if (metrics.clipped) {
        status = "reject";
        reject_reason = "clipped";
    } else if (metrics.peak_dbfs < -60.0) {
        status = "reject";
        reject_reason = "low_signal";
    }

    return RenderResult{
        .sample_id = sample_id,
        .rel_file = rel_file,
        .status = status,
        .reject_reason = reject_reason,
        .metrics = metrics,
        .effective_seed = effective_seed
    };
}

void print_schema_json() {
    const json schema = {
        {"engine", "synapssample_cli"},
        {"version", "0.3.0"},
        {"subcommands", {"run", "resume", "schema"}},
        {"voices", {
            {
                {"id", "kick_synth_voice"},
                {"label", "Kick Synth"},
                {"params", {
                    {{"name", "duration_sec"}, {"type", "float"}, {"default", 0.35}, {"min", 0.02}, {"max", 4.0}},
                    {{"name", "start_freq_hz"}, {"type", "float"}, {"default", 145.0}, {"min", 30.0}, {"max", 2000.0}},
                    {{"name", "end_freq_hz"}, {"type", "float"}, {"default", 46.0}, {"min", 20.0}, {"max", 500.0}},
                    {{"name", "gain"}, {"type", "float"}, {"default", 0.72}, {"min", 0.0}, {"max", 1.5}}
                }}
            },
            {
                {"id", "air_wind_voice"},
                {"label", "Air Wind"},
                {"params", {
                    {{"name", "duration_sec"}, {"type", "float"}, {"default", 1.2}, {"min", 0.05}, {"max", 30.0}},
                    {{"name", "cutoff_hz"}, {"type", "float"}, {"default", 650.0}, {"min", 80.0}, {"max", 12000.0}},
                    {{"name", "gust_rate_hz"}, {"type", "float"}, {"default", 1.3}, {"min", 0.05}, {"max", 20.0}},
                    {{"name", "gain"}, {"type", "float"}, {"default", 0.55}, {"min", 0.0}, {"max", 1.5}}
                }}
            },
            {
                {"id", "synapsdsp_voice"},
                {"label", "synapsDSP Voice"},
                {"params", {
                    {{"name", "module"}, {"type", "string"}, {"default", "deep_sub"}},
                    {{"name", "note"}, {"type", "int"}, {"default", 36}, {"min", 0}, {"max", 127}},
                    {{"name", "velocity"}, {"type", "int"}, {"default", 115}, {"min", 1}, {"max", 127}},
                    {{"name", "duration_sec"}, {"type", "float"}, {"default", 0.70}, {"min", 0.02}, {"max", 30.0}},
                    {{"name", "gain"}, {"type", "float"}, {"default", 0.85}, {"min", 0.0}, {"max", 1.5}}
                }}
            }
        }},
        {"modifiers", {
            {
                {"id", "svf_filter_modifier"},
                {"label", "SVF Filter"},
                {"params", {
                    {{"name", "mode"}, {"type", "enum"}, {"default", "lp"}, {"options", {"lp", "hp", "bp"}}},
                    {{"name", "cutoff_hz"}, {"type", "float"}, {"default", 1200.0}, {"min", 20.0}, {"max", 18000.0}},
                    {{"name", "q"}, {"type", "float"}, {"default", 0.707}, {"min", 0.1}, {"max", 12.0}},
                    {{"name", "drive"}, {"type", "float"}, {"default", 1.0}, {"min", 0.1}, {"max", 8.0}},
                    {{"name", "dry_wet"}, {"type", "float"}, {"default", 1.0}, {"min", 0.0}, {"max", 1.0}}
                }}
            },
            {
                {"id", "drive_modifier"},
                {"label", "Drive"},
                {"params", {
                    {{"name", "drive"}, {"type", "float"}, {"default", 1.0}, {"min", 1.0}, {"max", 16.0}},
                    {{"name", "dry_wet"}, {"type", "float"}, {"default", 1.0}, {"min", 0.0}, {"max", 1.0}}
                }}
            },
            {
                {"id", "delay_modifier"},
                {"label", "Delay"},
                {"params", {
                    {{"name", "delay_ms"}, {"type", "float"}, {"default", 180.0}, {"min", 1.0}, {"max", 2000.0}},
                    {{"name", "feedback"}, {"type", "float"}, {"default", 0.35}, {"min", 0.0}, {"max", 0.95}},
                    {{"name", "damping"}, {"type", "float"}, {"default", 0.25}, {"min", 0.0}, {"max", 0.95}},
                    {{"name", "dry_wet"}, {"type", "float"}, {"default", 0.35}, {"min", 0.0}, {"max", 1.0}}
                }}
            },
            {
                {"id", "synapsdsp_modifier"},
                {"label", "synapsDSP Modifier"},
                {"params", {
                    {{"name", "module"}, {"type", "string"}, {"default", "stereo_delay"}},
                    {{"name", "delay_time_ms"}, {"type", "float"}, {"default", 190.0}, {"min", 1.0}, {"max", 2000.0}},
                    {{"name", "feedback"}, {"type", "float"}, {"default", 0.35}, {"min", 0.0}, {"max", 0.95}},
                    {{"name", "damping"}, {"type", "float"}, {"default", 0.40}, {"min", 0.0}, {"max", 0.95}},
                    {{"name", "mix"}, {"type", "float"}, {"default", 0.25}, {"min", 0.0}, {"max", 1.0}},
                    {{"name", "dry_wet"}, {"type", "float"}, {"default", 1.0}, {"min", 0.0}, {"max", 1.0}}
                }}
            },
            {
                {"id", "transient_shaper_modifier"},
                {"label", "Transient Shaper"},
                {"params", {
                    {{"name", "attack"}, {"type", "float"}, {"default", 0.35}, {"min", -1.0}, {"max", 2.0}},
                    {{"name", "sustain"}, {"type", "float"}, {"default", 0.15}, {"min", -1.0}, {"max", 2.0}},
                    {{"name", "fast_ms"}, {"type", "float"}, {"default", 4.0}, {"min", 0.5}, {"max", 50.0}},
                    {{"name", "slow_ms"}, {"type", "float"}, {"default", 65.0}, {"min", 10.0}, {"max", 500.0}},
                    {{"name", "dry_wet"}, {"type", "float"}, {"default", 1.0}, {"min", 0.0}, {"max", 1.0}}
                }}
            },
            {
                {"id", "wavefolder_modifier"},
                {"label", "Wavefolder 2x OS"},
                {"params", {
                    {{"name", "fold_gain"}, {"type", "float"}, {"default", 2.2}, {"min", 0.1}, {"max", 12.0}},
                    {{"name", "post_lp_hz"}, {"type", "float"}, {"default", 7500.0}, {"min", 120.0}, {"max", 20000.0}},
                    {{"name", "dry_wet"}, {"type", "float"}, {"default", 0.65}, {"min", 0.0}, {"max", 1.0}}
                }}
            },
            {
                {"id", "mid_side_width_modifier"},
                {"label", "Mid-Side Width"},
                {"params", {
                    {{"name", "width"}, {"type", "float"}, {"default", 1.25}, {"min", 0.0}, {"max", 3.0}},
                    {{"name", "mono_crossover_hz"}, {"type", "float"}, {"default", 140.0}, {"min", 40.0}, {"max", 500.0}},
                    {{"name", "dry_wet"}, {"type", "float"}, {"default", 1.0}, {"min", 0.0}, {"max", 1.0}}
                }}
            }
        }}
    };
    std::cout << schema.dump(2) << '\n';
}

int run_engine(const std::string& mode, const std::string& target_arg) {
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    fs::path run_dir;
    json job;
    json state;

    if (mode == "run") {
        job = read_json_file(target_arg);
        validate_job(job);

        const std::string run_id = job.at("run_id").get<std::string>();
        const fs::path output_root = job.value("output_root", std::string("./01_raw"));
        run_dir = output_root / run_id;

        if (fs::exists(run_dir / "state.json")) {
            throw std::runtime_error(
                "Run-Ordner existiert bereits mit state.json (nutze 'resume' oder neuen run_id): " +
                run_dir.string());
        }

        fs::create_directories(run_dir / "wav");
        write_json_atomic(run_dir / "job_locked.json", job);

        const int total_items = resolve_total_items(job);
        state = build_initial_state(run_id, total_items);
        write_json_atomic(run_dir / "state.json", state);
        log_message(run_dir / "engine.log", "INFO", "Neuer Lauf gestartet: " + run_id);
    } else if (mode == "resume") {
        run_dir = fs::path(target_arg);
        if (!fs::exists(run_dir / "job_locked.json") || !fs::exists(run_dir / "state.json")) {
            throw std::runtime_error("Ungueltiger Run-Ordner fuer resume: " + run_dir.string());
        }

        job = read_json_file(run_dir / "job_locked.json");
        validate_job(job);
        state = read_json_file(run_dir / "state.json");

        std::error_code ec;
        fs::remove(run_dir / "stop.signal", ec);

        reconcile_with_manifest(run_dir, state);
        state["status"] = "running";
        state["pid"] = static_cast<long long>(::getpid());
        state["abort_reason"] = nullptr;
        state["updated_at_utc"] = utc_now_iso();
        write_json_atomic(run_dir / "state.json", state);
        log_message(run_dir / "engine.log", "INFO", "Lauf fortgesetzt in: " + run_dir.string());
    } else {
        throw std::runtime_error("Unbekannter Modus: " + mode);
    }

    const int total_items = state.at("total_items").get<int>();
    const bool abort_on_error = job.value("abort_on_error", false);

    std::set<int> done_set;
    for (const auto& v : state.at("completed_indices")) {
        done_set.insert(v.get<int>());
    }

    emit_event(run_dir, "run_started", {
        {"run_id", state.at("run_id")},
        {"mode", mode},
        {"total_items", total_items},
        {"already_completed", static_cast<int>(done_set.size())}
    });

    for (int i = 0; i < total_items; ++i) {
        if (done_set.find(i) != done_set.end()) {
            continue;
        }

        const bool stop_file_present = fs::exists(run_dir / "stop.signal");
        if (g_stop_requested.load(std::memory_order_relaxed) || stop_file_present) {
            state["status"] = "aborted";
            state["abort_reason"] = stop_file_present ? "stop_signal_file" : "signal_interrupt";
            state["updated_at_utc"] = utc_now_iso();
            write_json_atomic(run_dir / "state.json", state);

            log_message(run_dir / "engine.log", "WARN",
                        "Sauberer Abbruch bei Index " + std::to_string(i));
            emit_event(run_dir, "run_aborted", {
                {"run_id", state.at("run_id")},
                {"next_index", i},
                {"last_completed_index", state.at("last_completed_index")}
            });
            return 10;
        }

        const std::string sample_id = format_index_id(state.at("run_id").get<std::string>(), i);
        emit_event(run_dir, "item_started", {
            {"index", i},
            {"total", total_items},
            {"sample_id", sample_id}
        });

        try {
            const RenderResult res = render_item(job, run_dir, i);

            const json manifest_entry = {
                {"index", i},
                {"sample_id", res.sample_id},
                {"file", res.rel_file},
                {"status", res.status},
                {"reject_reason", res.reject_reason.empty() ? json(nullptr) : json(res.reject_reason)},
                {"effective_seed", res.effective_seed},
                {"metrics", {
                    {"peak_dbfs", res.metrics.peak_dbfs},
                    {"rms_dbfs", res.metrics.rms_dbfs},
                    {"clipped", res.metrics.clipped}
                }},
                {"created_at_utc", utc_now_iso()}
            };
            append_jsonl_line(run_dir / "manifest.jsonl", manifest_entry);

            done_set.insert(i);
            std::vector<int> done_vec(done_set.begin(), done_set.end());
            state["completed_indices"] = done_vec;
            state["completed_count"] = static_cast<int>(done_vec.size());
            state["last_completed_index"] = i;
            state["updated_at_utc"] = utc_now_iso();
            write_json_atomic(run_dir / "state.json", state);

            emit_event(run_dir, "item_done", {
                {"index", i},
                {"total", total_items},
                {"sample_id", res.sample_id},
                {"status", res.status},
                {"file", res.rel_file},
                {"peak_dbfs", res.metrics.peak_dbfs},
                {"rms_dbfs", res.metrics.rms_dbfs}
            });
        } catch (const std::exception& ex) {
            log_message(run_dir / "engine.log", "ERROR",
                        "Fehler bei Index " + std::to_string(i) + ": " + ex.what());
            emit_event(run_dir, "warning", {
                {"index", i},
                {"sample_id", sample_id},
                {"message", ex.what()}
            });

            if (abort_on_error) {
                state["status"] = "failed";
                state["abort_reason"] = ex.what();
                state["updated_at_utc"] = utc_now_iso();
                write_json_atomic(run_dir / "state.json", state);

                emit_event(run_dir, "run_failed", {
                    {"index", i},
                    {"error", ex.what()}
                });
                return 20;
            }
        }
    }

    state["status"] = "completed";
    state["updated_at_utc"] = utc_now_iso();
    write_json_atomic(run_dir / "state.json", state);

    log_message(run_dir / "engine.log", "INFO", "Lauf erfolgreich abgeschlossen.");
    emit_event(run_dir, "run_completed", {
        {"run_id", state.at("run_id")},
        {"completed_count", state.at("completed_count")},
        {"total_items", total_items}
    });
    return 0;
}

fs::path resolve_run_dir(const std::string& target_arg) {
    const fs::path direct(target_arg);
    if (fs::exists(direct / "manifest.jsonl") || fs::exists(direct)) {
        return direct;
    }
    const fs::path raw_candidate = fs::path("01_raw") / target_arg;
    if (fs::exists(raw_candidate)) {
        return raw_candidate;
    }
    return direct;
}

int print_run_summary_json(const std::string& target_arg) {
    const fs::path run_dir = resolve_run_dir(target_arg);
    const fs::path manifest_path = run_dir / "manifest.jsonl";
    if (!fs::exists(manifest_path)) {
        throw std::runtime_error("manifest.jsonl nicht gefunden unter: " + manifest_path.string());
    }

    std::ifstream ifs(manifest_path, std::ios::in);
    if (!ifs.is_open()) {
        throw std::runtime_error("Kann manifest.jsonl nicht oeffnen: " + manifest_path.string());
    }

    int total = 0;
    int keep_count = 0;
    int reject_count = 0;
    std::map<std::string, int> reject_reasons;
    std::vector<std::string> keep_files;

    bool has_peak = false;
    double min_peak = 0.0, max_peak = 0.0, sum_peak = 0.0;
    bool has_rms = false;
    double min_rms = 0.0, max_rms = 0.0, sum_rms = 0.0;

    std::string line;
    while (std::getline(ifs, line)) {
        if (line.empty()) {
            continue;
        }
        const json rec = json::parse(line);
        ++total;

        const std::string status = rec.value("status", std::string("unknown"));
        if (status == "keep") {
            ++keep_count;
            if (rec.contains("file") && rec["file"].is_string()) {
                keep_files.push_back((run_dir / rec["file"].get<std::string>()).string());
            }
        } else if (status == "reject") {
            ++reject_count;
            const std::string reason = (rec.contains("reject_reason") && rec["reject_reason"].is_string() && !rec["reject_reason"].get<std::string>().empty())
                                           ? rec["reject_reason"].get<std::string>()
                                           : std::string("unspecified");
            reject_reasons[reason] += 1;
        }

        if (rec.contains("metrics") && rec["metrics"].is_object()) {
            const auto& m = rec["metrics"];
            if (m.contains("peak_dbfs") && m["peak_dbfs"].is_number()) {
                const double v = m["peak_dbfs"].get<double>();
                if (!has_peak) {
                    min_peak = max_peak = v;
                    has_peak = true;
                } else {
                    min_peak = std::min(min_peak, v);
                    max_peak = std::max(max_peak, v);
                }
                sum_peak += v;
            }
            if (m.contains("rms_dbfs") && m["rms_dbfs"].is_number()) {
                const double v = m["rms_dbfs"].get<double>();
                if (!has_rms) {
                    min_rms = max_rms = v;
                    has_rms = true;
                } else {
                    min_rms = std::min(min_rms, v);
                    max_rms = std::max(max_rms, v);
                }
                sum_rms += v;
            }
        }
    }

    auto round2 = [](double x) { return std::round(x * 100.0) / 100.0; };

    json peak_stats = nullptr;
    if (has_peak && total > 0) {
        peak_stats = json{
            {"min_dbfs", round2(min_peak)},
            {"max_dbfs", round2(max_peak)},
            {"avg_dbfs", round2(sum_peak / static_cast<double>(total))}
        };
    }

    json rms_stats = nullptr;
    if (has_rms && total > 0) {
        rms_stats = json{
            {"min_dbfs", round2(min_rms)},
            {"max_dbfs", round2(max_rms)},
            {"avg_dbfs", round2(sum_rms / static_cast<double>(total))}
        };
    }

    const json out = {
        {"run_dir", run_dir.string()},
        {"total", total},
        {"keep", keep_count},
        {"reject", reject_count},
        {"reject_reasons", reject_reasons},
        {"peak_dbfs", peak_stats},
        {"rms_dbfs", rms_stats},
        {"keep_files", keep_files}
    };
    std::cout << out.dump(2) << '\n';
    return 0;
}

void print_usage() {
    std::cerr
        << "Verwendung:\n"
        << "  synapssample_cli run <job.json>\n"
        << "  synapssample_cli resume <run_dir>\n"
        << "  synapssample_cli post <raw_run_dir> <proc_cfg.json>\n"
        << "  synapssample_cli export <proc_run_dir> <export_cfg.json>\n"
        << "  synapssample_cli schema\n"
        << "  synapssample_cli summary <run_dir_oder_run_id>\n";
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            print_usage();
            return 1;
        }

        const std::string cmd = argv[1];
        if (cmd == "schema") {
            print_schema_json();
            return 0;
        }
        if ((cmd == "run" || cmd == "resume") && argc == 3) {
            return run_engine(cmd, argv[2]);
        }
        if (cmd == "post" && argc == 4) {
            return synaps::post::run_post_process(argv[2], argv[3], &utc_now_iso);
        }
        if (cmd == "export" && argc == 4) {
            return synaps::export_pack::run_export_pack(argv[2], argv[3], &utc_now_iso);
        }
        if (cmd == "summary" && argc == 3) {
            return print_run_summary_json(argv[2]);
        }

        print_usage();
        return 1;
    } catch (const std::exception& ex) {
        std::cerr << "Fataler Fehler: " << ex.what() << '\n';
        return 2;
    }
}
