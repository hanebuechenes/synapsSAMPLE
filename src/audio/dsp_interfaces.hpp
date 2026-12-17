#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace synaps::audio {

struct RenderContext {
    int sample_rate = 48000;
    int channels = 2;
    int block_size = 256;
    uint64_t seed = 1;
    int item_index = 0;
};

class IVoice {
public:
    virtual ~IVoice() = default;
    virtual std::string id() const = 0;
    virtual void prepare(const RenderContext& ctx, const nlohmann::json& params) = 0;
    virtual void reset(uint64_t seed) = 0;
    // Fuellt interleaved Audio-Buffer (channels * num_frames floats)
    virtual void render_interleaved(std::vector<float>& out_interleaved, int num_frames) = 0;
};

class IModifier {
public:
    virtual ~IModifier() = default;
    virtual std::string id() const = 0;
    virtual void prepare(const RenderContext& ctx, const nlohmann::json& params) = 0;
    virtual void reset(uint64_t seed) = 0;
    virtual void process_interleaved(std::vector<float>& io_interleaved, int num_frames) = 0;
};

} // namespace synaps::audio
