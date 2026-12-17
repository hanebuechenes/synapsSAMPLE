#pragma once

#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace synaps::keys {

struct KeySpan {
    int low_midi = 0;
    int high_midi = 127;
    std::string low_name;
    std::string high_name;
    std::optional<int> root_midi;
    std::optional<std::string> root_name;
};

// Parst "C1", "F#2", "Bb3", "Db-1" oder eine Zahl "0".."127".
int parse_midi_note(const nlohmann::json& val);

// Formatiert eine MIDI-Note (0..127) als z. B. "C1", "F#2".
std::string midi_to_note_name(int midi);

// Parst "C1..C4", "36..60" oder ein Objekt {"low": "C1", "high": "C4", "root": "C2"}.
KeySpan parse_key_span(const nlohmann::json& range_val, const nlohmann::json& root_val = nullptr);

// Loest eine Liste oder Range von Noten/MIDI-Werten in MIDI-Ints auf.
std::vector<int> resolve_note_list(const nlohmann::json& val);

// Schreibt key_range und optional root_note in ein Manifest-Objekt.
void apply_key_metadata_to_manifest(nlohmann::json& manifest, const nlohmann::json& cfg);

} // namespace synaps::keys
