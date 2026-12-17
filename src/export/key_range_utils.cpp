#include "export/key_range_utils.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace synaps::keys {
namespace {

int semitone_from_letter(char c) {
    switch (static_cast<char>(std::toupper(static_cast<unsigned char>(c)))) {
        case 'C': return 0;
        case 'D': return 2;
        case 'E': return 4;
        case 'F': return 5;
        case 'G': return 7;
        case 'A': return 9;
        case 'B':
        case 'H': return 11;
        default: throw std::invalid_argument(std::string("Ungueltiger Notenbuchstabe: ") + c);
    }
}

std::string trim_copy(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

int parse_note_string(const std::string& raw) {
    const std::string s = trim_copy(raw);
    if (s.empty()) {
        throw std::invalid_argument("Leere Notenangabe");
    }

    // Reine Zahl als MIDI-Note zulassen
    bool all_digits = true;
    size_t start_idx = 0;
    if (s[0] == '-' || s[0] == '+') {
        start_idx = 1;
        all_digits = (s.size() > 1);
    }
    for (size_t i = start_idx; i < s.size(); ++i) {
        if (!std::isdigit(static_cast<unsigned char>(s[i]))) {
            all_digits = false;
            break;
        }
    }
    if (all_digits) {
        int m = std::stoi(s);
        return std::clamp(m, 0, 127);
    }

    // Notenname: z. B. C1, C#1, Db2, F#2, A-1
    size_t pos = 0;
    int base = semitone_from_letter(s[pos++]);
    if (pos < s.size() && (s[pos] == '#' || s[pos] == 's')) {
        base += 1;
        ++pos;
    } else if (pos < s.size() && (s[pos] == 'b' || s[pos] == 'f')) {
        base -= 1;
        ++pos;
    }

    if (pos >= s.size()) {
        throw std::invalid_argument("Fehlende Oktave in Notenangabe: " + raw);
    }

    int octave = 0;
    try {
        octave = std::stoi(s.substr(pos));
    } catch (...) {
        throw std::invalid_argument("Ungueltige Oktave in Notenangabe: " + raw);
    }

    const int midi = (octave + 1) * 12 + base;
    if (midi < 0 || midi > 127) {
        throw std::out_of_range("MIDI-Note ausserhalb 0..127 in Notenangabe: " + raw);
    }
    return midi;
}

} // namespace

int parse_midi_note(const nlohmann::json& val) {
    if (val.is_number_integer() || val.is_number_unsigned()) {
        return std::clamp(val.get<int>(), 0, 127);
    }
    if (val.is_number_float()) {
        return std::clamp(static_cast<int>(std::llround(val.get<double>())), 0, 127);
    }
    if (val.is_string()) {
        return parse_note_string(val.get<std::string>());
    }
    throw std::invalid_argument("Ungueltiger Typ fuer MIDI-Note");
}

std::string midi_to_note_name(int midi) {
    static constexpr const char* kNames[12] = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
    };
    const int m = std::clamp(midi, 0, 127);
    const int octave = (m / 12) - 1;
    return std::string(kNames[m % 12]) + std::to_string(octave);
}

KeySpan parse_key_span(const nlohmann::json& range_val, const nlohmann::json& root_val) {
    KeySpan span;
    if (range_val.is_string()) {
        const std::string s = range_val.get<std::string>();
        auto sep = s.find("..");
        if (sep == std::string::npos) {
            int single = parse_note_string(s);
            span.low_midi = single;
            span.high_midi = single;
        } else {
            const std::string left = s.substr(0, sep);
            const std::string right = s.substr(sep + 2);
            span.low_midi = parse_note_string(left);
            span.high_midi = parse_note_string(right);
            if (span.low_midi > span.high_midi) {
                std::swap(span.low_midi, span.high_midi);
            }
        }
    } else if (range_val.is_object()) {
        if (range_val.contains("low") && !range_val["low"].is_null()) {
            span.low_midi = parse_midi_note(range_val["low"]);
        }
        if (range_val.contains("high") && !range_val["high"].is_null()) {
            span.high_midi = parse_midi_note(range_val["high"]);
        }
        if (span.low_midi > span.high_midi) {
            std::swap(span.low_midi, span.high_midi);
        }
        if (range_val.contains("root") && !range_val["root"].is_null()) {
            int r = parse_midi_note(range_val["root"]);
            span.root_midi = r;
            span.root_name = midi_to_note_name(r);
        }
    } else if (range_val.is_array() && range_val.size() == 2) {
        span.low_midi = parse_midi_note(range_val[0]);
        span.high_midi = parse_midi_note(range_val[1]);
        if (span.low_midi > span.high_midi) {
            std::swap(span.low_midi, span.high_midi);
        }
    } else {
        throw std::invalid_argument("Ungueltiges Format fuer key_range");
    }

    span.low_name = midi_to_note_name(span.low_midi);
    span.high_name = midi_to_note_name(span.high_midi);

    if (!root_val.is_null()) {
        int r = parse_midi_note(root_val);
        span.root_midi = r;
        span.root_name = midi_to_note_name(r);
    }

    return span;
}

std::vector<int> resolve_note_list(const nlohmann::json& val) {
    std::vector<int> out;
    if (val.is_array()) {
        for (const auto& item : val) {
            if (item.is_string()) {
                const std::string str = item.get<std::string>();
                if (str.find("..") != std::string::npos) {
                    KeySpan sp = parse_key_span(str);
                    for (int m = sp.low_midi; m <= sp.high_midi; ++m) {
                        out.push_back(m);
                    }
                    continue;
                }
            }
            out.push_back(parse_midi_note(item));
        }
        return out;
    }
    if (val.is_string()) {
        const std::string str = val.get<std::string>();
        if (str.find("..") != std::string::npos) {
            KeySpan sp = parse_key_span(str);
            for (int m = sp.low_midi; m <= sp.high_midi; ++m) {
                out.push_back(m);
            }
            return out;
        }
        out.push_back(parse_midi_note(str));
        return out;
    }
    throw std::invalid_argument("Ungueltige Notenliste");
}

void apply_key_metadata_to_manifest(nlohmann::json& manifest, const nlohmann::json& cfg) {
    if (!cfg.is_object()) {
        return;
    }
    nlohmann::json root_arg = cfg.contains("root_note") ? cfg["root_note"] : nlohmann::json(nullptr);

    if (cfg.contains("key_range") && !cfg["key_range"].is_null()) {
        KeySpan span = parse_key_span(cfg["key_range"], root_arg);
        manifest["key_range"] = {
            {"low_midi", span.low_midi},
            {"high_midi", span.high_midi},
            {"low_note", span.low_name},
            {"high_note", span.high_name},
        };
        if (span.root_midi.has_value()) {
            manifest["root_note"] = {
                {"midi", *span.root_midi},
                {"note", *span.root_name},
            };
        }
    } else if (!root_arg.is_null()) {
        int r = parse_midi_note(root_arg);
        manifest["root_note"] = {
            {"midi", r},
            {"note", midi_to_note_name(r)},
        };
    }
}

} // namespace synaps::keys
