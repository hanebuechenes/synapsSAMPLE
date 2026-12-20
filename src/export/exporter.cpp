#include "export/exporter.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace synaps::export_pack {
namespace {

std::string sanitize_mpc_stem(const std::string& raw_stem, size_t max_len) {
    std::string clean;
    clean.reserve(raw_stem.size());
    for (unsigned char ch : raw_stem) {
        if (std::isalnum(ch) || ch == '_' || ch == '-') {
            clean.push_back(static_cast<char>(ch));
        } else if (ch == ' ' || ch == '.') {
            clean.push_back('_');
        }
    }
    if (clean.empty()) {
        clean = "SAMPLE";
    }
    if (max_len > 0 && clean.size() > max_len) {
        const size_t h = std::hash<std::string>{}(raw_stem) & 0xFFFFu;
        std::ostringstream oss;
        oss << "h" << std::hex << std::setw(4) << std::setfill('0') << h;
        const std::string hash_tag = oss.str();

        // Versuche, _<4-digit-index> oder _<4-digit-index>_p<nn> am Ende zu erhalten
        std::string tail;
        size_t tail_start = clean.size();
        for (size_t i = 0; i + 5 <= clean.size(); ++i) {
            if (clean[i] == '_' &&
                std::isdigit(static_cast<unsigned char>(clean[i + 1])) &&
                std::isdigit(static_cast<unsigned char>(clean[i + 2])) &&
                std::isdigit(static_cast<unsigned char>(clean[i + 3])) &&
                std::isdigit(static_cast<unsigned char>(clean[i + 4]))) {
                size_t end_pos = i + 5;
                if (end_pos < clean.size() && clean[end_pos] == '_') {
                    size_t p_pos = end_pos + 1;
                    while (p_pos < clean.size() && std::isalnum(static_cast<unsigned char>(clean[p_pos]))) {
                        ++p_pos;
                    }
                    end_pos = p_pos;
                }
                if (end_pos == clean.size() || (end_pos < clean.size() && clean[end_pos] == '_')) {
                    tail_start = i;
                }
            }
        }
        if (tail_start < clean.size() && (clean.size() - tail_start) <= (max_len / 2)) {
            tail = clean.substr(tail_start);
        }

        const size_t sep_len = 1; // '_' vor hash_tag
        const size_t reserved = hash_tag.size() + tail.size() + sep_len;
        if (max_len > reserved + 2) {
            const size_t head_len = max_len - reserved;
            std::string head = clean.substr(0, head_len);
            while (!head.empty() && (head.back() == '_' || head.back() == '-')) {
                head.pop_back();
            }
            if (head.empty()) head = "S";
            clean = head + "_" + hash_tag + tail;
        } else {
            clean.resize(max_len);
        }
    }
    return clean;
}

} // namespace

int run_export_pack(const std::string& proc_run_dir_str,
                    const std::string& export_cfg_path_str,
                    std::string (*now_iso_fn)()) {
    const fs::path proc_dir(proc_run_dir_str);
    const fs::path proc_manifest_path = proc_dir / "manifest_proc.jsonl";
    if (!fs::exists(proc_manifest_path)) {
        throw std::runtime_error("manifest_proc.jsonl nicht gefunden in: " + proc_dir.string());
    }

    json exp_cfg;
    {
        std::ifstream ifs(export_cfg_path_str);
        if (!ifs.is_open()) {
            throw std::runtime_error("Kann export_cfg nicht oeffnen: " + export_cfg_path_str);
        }
        ifs >> exp_cfg;
    }

    const std::string pack_id = exp_cfg.value("pack_id", proc_dir.filename().string() + "_pack");
    const fs::path export_root = exp_cfg.value("output_root", std::string("./04_exports"));
    const fs::path pack_dir = export_root / pack_id;
    const bool include_warn = exp_cfg.value("include_warn", true);
    const size_t mpc_max_len = static_cast<size_t>(std::max(8, exp_cfg.value("mpc_max_name_len", 32)));

    std::vector<std::string> targets = {"mpc_x", "ableton_live"};
    if (exp_cfg.contains("targets") && exp_cfg["targets"].is_array() && !exp_cfg["targets"].empty()) {
        targets.clear();
        for (const auto& t : exp_cfg["targets"]) {
            if (t.is_string()) {
                targets.push_back(t.get<std::string>());
            }
        }
    }

    fs::create_directories(pack_dir);
    for (const auto& t : targets) {
        fs::create_directories(pack_dir / t / "samples");
    }

    std::map<std::string, json> merged_by_id;
    const fs::path existing_manifest_path = pack_dir / "pack_manifest.json";
    if (fs::exists(existing_manifest_path)) {
        try {
            std::ifstream e_ifs(existing_manifest_path);
            json prev;
            e_ifs >> prev;
            if (prev.contains("samples") && prev["samples"].is_array()) {
                for (const auto& s : prev["samples"]) {
                    if (s.is_object() && s.contains("proc_sample_id") && s["proc_sample_id"].is_string()) {
                        merged_by_id[s["proc_sample_id"].get<std::string>()] = s;
                    }
                }
            }
        } catch (...) {
        }
    }

    std::ifstream m_ifs(proc_manifest_path);
    std::string line;
    int exported_count = 0;
    int skipped_count = 0;

    while (std::getline(m_ifs, line)) {
        if (line.empty()) {
            continue;
        }
        const json rec = json::parse(line);
        const std::string status = rec.value("status", std::string("keep"));
        const bool allowed = (status == "keep") || (include_warn && status == "warn");
        if (!allowed || !rec.contains("file") || !rec["file"].is_string()) {
            ++skipped_count;
            continue;
        }

        const fs::path src_wav = proc_dir / rec["file"].get<std::string>();
        if (!fs::exists(src_wav)) {
            ++skipped_count;
            continue;
        }

        const std::string proc_sample_id = rec.value("proc_sample_id", src_wav.stem().string());
        const std::string ableton_filename = proc_sample_id + ".wav";
        const std::string mpc_filename = sanitize_mpc_stem(proc_sample_id, mpc_max_len) + ".WAV";

        json target_files = json::object();
        for (const auto& t : targets) {
            const std::string out_name = (t == "mpc_x") ? mpc_filename : ableton_filename;
            const fs::path dst_wav = pack_dir / t / "samples" / out_name;
            fs::copy_file(src_wav, dst_wav, fs::copy_options::overwrite_existing);
            target_files[t] = t + "/samples/" + out_name;
        }

        merged_by_id[proc_sample_id] = {
            {"proc_sample_id", proc_sample_id},
            {"source_sample_id", rec.value("source_sample_id", "")},
            {"status", status},
            {"files", target_files},
            {"metrics_after", rec.value("metrics_after", json::object())}
        };
        ++exported_count;
    }

    json exported_items = json::array();
    for (const auto& kv : merged_by_id) {
        exported_items.push_back(kv.second);
    }

    {
        std::ofstream tfs(pack_dir / "TRACKLIST.csv", std::ios::out | std::ios::trunc);
        tfs << "proc_sample_id,source_sample_id,status,peak_dbfs,rms_dbfs\n";
        for (const auto& s : exported_items) {
            const auto& m = s.contains("metrics_after") && s["metrics_after"].is_object()
                                ? s["metrics_after"]
                                : json::object();
            tfs << s.value("proc_sample_id", "") << ","
                << s.value("source_sample_id", "") << ","
                << s.value("status", "") << ","
                << m.value("peak_dbfs", 0.0) << ","
                << m.value("rms_dbfs", 0.0) << "\n";
        }
    }

    {
        std::ofstream rfs(pack_dir / "README_PACK_SPEC.txt", std::ios::out | std::ios::trunc);
        rfs << "synapsLABS Sample Pack\n"
            << "Pack ID: " << pack_id << "\n"
            << "Format: 24-bit WAV / 48000 Hz\n"
            << "Samples: " << exported_items.size() << "\n";
    }

    {
        std::ofstream lfs(pack_dir / "LICENSE_synapsLABS_Sample.txt", std::ios::out | std::ios::trunc);
        lfs << "synapsLABS Sample License (Royalty-Free)\n"
            << "Kommerzielle Nutzung in Musik, Live-Sets und Videos erlaubt.\n"
            << "Weiterverkauf, Redistribution oder KI-Training untersagt.\n";
    }

    const json pack_manifest = {
        {"pack_id", pack_id},
        {"source_proc_dir", proc_dir.string()},
        {"created_at_utc", now_iso_fn()},
        {"targets", targets},
        {"exported_count", static_cast<int>(exported_items.size())},
        {"skipped_count", skipped_count},
        {"samples", exported_items}
    };

    {
        std::ofstream ofs(existing_manifest_path, std::ios::out | std::ios::trunc);
        ofs << pack_manifest.dump(2) << '\n';
        ofs.flush();
    }

    if (exp_cfg.value("zip_release", false)) {
        const fs::path zip_path = export_root / (pack_id + ".zip");
        const std::string cmd = "cd " + export_root.string() + " && zip -qr " + zip_path.filename().string() + " " + pack_id;
        const int rc = std::system(cmd.c_str());
        if (rc != 0) {
            std::cerr << "WARN: zip_release fehlgeschlagen (rc=" << rc << ")\n";
        } else {
            std::cout << "Release-ZIP erstellt: " << zip_path.string() << "\n";
        }
    }

    std::cout << "Export fertig: " << exported_count << " Samples aktualisiert (gesamt im Pack: "
              << exported_items.size() << ") nach " << pack_dir.string() << '\n';
    return 0;
}

} // namespace synaps::export_pack
