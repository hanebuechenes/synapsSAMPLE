cmake_minimum_required(VERSION 3.20)
project(synapssample_cli VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

find_package(nlohmann_json 3.11.0 QUIET)
if(NOT nlohmann_json_FOUND)
    include(FetchContent)
    FetchContent_Declare(
        nlohmann_json
        URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()

add_executable(synapssample_cli
    src/synth/bass_synth_voice.cpp
    src/synth/pad_synth_voice.cpp
    src/synth/piano_synth_voice.cpp
    src/synth/fm_bell_voice.cpp
    src/synth/pluck_synth_voice.cpp
    src/synth/supersaw_synth_voice.cpp
    src/synth/sub_drone_voice.cpp
  src/synth/synaps_drum_voice.cpp
    src/main.cpp
    src/post/post_processor.cpp
    src/export/exporter.cpp
    src/export/key_range_utils.cpp
    src/capture/hardware_capture.cpp
)

target_include_directories(synapssample_cli PRIVATE src)
target_link_libraries(synapssample_cli PRIVATE nlohmann_json::nlohmann_json m ${CMAKE_DL_LIBS})

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(synapssample_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()
