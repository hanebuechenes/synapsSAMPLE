#pragma once

#include <nlohmann/json.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>

namespace synaps::synth {

inline int note_name_to_midi(const std::string& raw) {
    std::string s;
    for (char c : raw) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            s.push_back(c);
        }
    }
    if (s.empty()) return 60;

    bool is_num = true;
    size_t idx = 0;
    if (s[0] == '-' || s[0] == '+') {
        idx = 1;
        is_num = s.size() > 1;
    }
    for (size_t i = idx; i < s.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) {
            is_num = false;
            break;
        }
    }
    if (is_num) {
        return std::clamp(std::stoi(s), 0, 127);
    }

    int base = 0;
    switch (static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])))) {
        case 'C': base = 0; break;
        case 'D': base = 2; break;
        case 'E': base = 4; break;
        case 'F': base = 5; break;
        case 'G': base = 7; break;
        case 'A': base = 9; break;
        case 'B':
        case 'H': base = 11; break;
        default: return 60;
    }

    size_t pos = 1;
    if (pos < s.size() && (s[pos] == '#' || s[pos] == 's')) {
        base += 1;
        ++pos;
    } else if (pos < s.size() && (s[pos] == 'b' || s[pos] == 'f')) {
        base -= 1;
        ++pos;
    }

    if (pos >= s.size()) return 60;
    int octave = std::stoi(s.substr(pos));
    return std::clamp((octave + 1) * 12 + base, 0, 127);
}

inline double midi_to_freq_hz(double midi_note) {
    return 440.0 * std::pow(2.0, (midi_note - 69.0) / 12.0);
}

inline double resolve_voice_freq_hz(const nlohmann::json& params, double default_hz) {
    if (params.is_object()) {
        if (params.contains("freq_hz") && params["freq_hz"].is_number()) {
            return std::max(10.0, params["freq_hz"].get<double>());
        }
        if (params.contains("start_freq_hz") && params["start_freq_hz"].is_number()) {
            return std::max(10.0, params["start_freq_hz"].get<double>());
        }
        if (params.contains("note") && params["note"].is_string()) {
            int m = note_name_to_midi(params["note"].get<std::string>());
            return midi_to_freq_hz(static_cast<double>(m));
        }
        if (params.contains("midi_note") && !params["midi_note"].is_null()) {
            if (params["midi_note"].is_number()) {
                return midi_to_freq_hz(params["midi_note"].get<double>());
            }
            if (params["midi_note"].is_string()) {
                int m = note_name_to_midi(params["midi_note"].get<std::string>());
                return midi_to_freq_hz(static_cast<double>(m));
            }
        }
    }
    return default_hz;
}

} // namespace synaps::synth
