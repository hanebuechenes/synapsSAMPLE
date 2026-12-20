#pragma once

#include "audio/dsp_interfaces.hpp"

#include <dlfcn.h>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace synaps::audio {

extern "C" {

enum SynapsDspStatus {
    SYNAPS_DSP_OK = 0,
    SYNAPS_DSP_ERR_INVALID_ARG = -1,
    SYNAPS_DSP_ERR_UNSUPPORTED = -2,
    SYNAPS_DSP_ERR_INTERNAL = -3,
};

enum SynapsDspEventType {
    SYNAPS_DSP_EVENT_NOTE_ON = 1,
    SYNAPS_DSP_EVENT_NOTE_OFF = 2,
    SYNAPS_DSP_EVENT_CTRL = 3,
    SYNAPS_DSP_EVENT_GATE = 4,
};

typedef struct synaps_dsp_param_info_t {
    uint32_t index;
    char id[64];
    char name[64];
    char unit[16];
    char group[64];
    float min_val;
    float max_val;
    float default_val;
    float step_val;
    uint32_t curve;
    uint32_t flags;
} synaps_dsp_param_info_t;

typedef struct synaps_dsp_event_t {
    uint32_t sample_offset;
    uint32_t type;
    int32_t channel;
    int32_t data1;
    int32_t data2;
    float value;
} synaps_dsp_event_t;

typedef struct synaps_dsp_io_spec_t {
    uint32_t audio_inputs;
    uint32_t audio_outputs;
    uint32_t mod_inputs;
    uint32_t mod_outputs;
    uint32_t max_block_size;
} synaps_dsp_io_spec_t;

typedef struct synaps_dsp_process_ctx_t {
    const float* const* audio_in;
    float* const* audio_out;
    const float* const* mod_in;
    float* const* mod_out;
    const synaps_dsp_event_t* events;
    uint32_t num_events;
    uint32_t num_frames;
    double sample_rate;
} synaps_dsp_process_ctx_t;

typedef int32_t (*synaps_dsp_create_fn)(double sr, uint32_t max_block, void** out_inst);
typedef void (*synaps_dsp_destroy_fn)(void* inst);
typedef int32_t (*synaps_dsp_reset_fn)(void* inst, uint64_t seed);
typedef int32_t (*synaps_dsp_set_sample_rate_fn)(void* inst, double sr, uint32_t max_block);
typedef void (*synaps_dsp_get_io_spec_fn)(void* inst, synaps_dsp_io_spec_t* out_io);
typedef uint32_t (*synaps_dsp_get_param_count_fn)(void* inst);
typedef int32_t (*synaps_dsp_get_param_info_fn)(void* inst, uint32_t index, synaps_dsp_param_info_t* out_info);
typedef int32_t (*synaps_dsp_set_param_fn)(void* inst, uint32_t index, float value);
typedef float (*synaps_dsp_get_param_fn)(void* inst, uint32_t index);
typedef int32_t (*synaps_dsp_process_fn)(void* inst, const synaps_dsp_process_ctx_t* ctx);

typedef struct synaps_dsp_api_t {
    uint32_t abi_major;
    uint32_t abi_minor;
    synaps_dsp_create_fn create;
    synaps_dsp_destroy_fn destroy;
    synaps_dsp_reset_fn reset;
    synaps_dsp_set_sample_rate_fn set_sample_rate;
    synaps_dsp_get_io_spec_fn get_io_spec;
    synaps_dsp_get_param_count_fn get_param_count;
    synaps_dsp_get_param_info_fn get_param_info;
    synaps_dsp_set_param_fn set_param;
    synaps_dsp_get_param_fn get_param;
    synaps_dsp_process_fn process;
} synaps_dsp_api_t;

typedef const synaps_dsp_api_t* (*synaps_dsp_get_api_fn)(void);

} // extern "C"

namespace detail {

inline std::filesystem::path resolve_so_path(const std::string& so_or_mod_id) {
    namespace fs = std::filesystem;
    fs::path p(so_or_mod_id);
    if (fs::exists(p) && p.extension() == ".so") {
        return p;
    }
    std::string mod_name = so_or_mod_id;
    if (const auto pos = mod_name.rfind('.'); pos != std::string::npos) {
        mod_name = mod_name.substr(pos + 1);
    }
    const std::vector<fs::path> roots = {
        "/home/cyrano/data/cloud.local.lan/3CODE/apps/synapsDSP/modules",
        "../synapsDSP/modules",
        "./modules"
    };
    for (const auto& root : roots) {
        fs::path cand1 = root / (mod_name + ".synapsdsp") / "bin/linux_x86_64" / ("lib" + mod_name + ".so");
        if (fs::exists(cand1)) return cand1;
        fs::path cand2 = root / mod_name / "bin/linux_x86_64" / ("lib" + mod_name + ".so");
        if (fs::exists(cand2)) return cand2;
    }
    throw std::runtime_error("synapsDSP shared library not found for: " + so_or_mod_id);
}

class LoadedDspLib {
public:
    explicit LoadedDspLib(const std::filesystem::path& so_path) {
        handle_ = ::dlopen(so_path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle_) {
            throw std::runtime_error(std::string("dlopen failed for ") + so_path.string() + ": " + ::dlerror());
        }
        auto get_api = reinterpret_cast<synaps_dsp_get_api_fn>(::dlsym(handle_, "synaps_dsp_get_api"));
        if (!get_api) {
            const char* err = ::dlerror();
            ::dlclose(handle_);
            handle_ = nullptr;
            throw std::runtime_error(std::string("dlsym synaps_dsp_get_api failed: ") + (err ? err : ""));
        }
        api_ = get_api();
        if (!api_ || !api_->create || !api_->destroy || !api_->process) {
            ::dlclose(handle_);
            handle_ = nullptr;
            throw std::runtime_error("Invalid synaps_dsp_api_t returned by " + so_path.string());
        }
    }

    ~LoadedDspLib() {
        if (handle_) {
            ::dlclose(handle_);
            handle_ = nullptr;
        }
    }

    LoadedDspLib(const LoadedDspLib&) = delete;
    LoadedDspLib& operator=(const LoadedDspLib&) = delete;

    const synaps_dsp_api_t* api() const { return api_; }

private:
    void* handle_ = nullptr;
    const synaps_dsp_api_t* api_ = nullptr;
};

class DspInstance {
public:
    DspInstance(const std::string& so_or_mod_id, int sample_rate, int block_size)
        : lib_(resolve_so_path(so_or_mod_id)) {
        const auto* api = lib_.api();
        if (api->create(static_cast<double>(sample_rate), static_cast<uint32_t>(std::max(1, block_size)), &inst_) != SYNAPS_DSP_OK || !inst_) {
            throw std::runtime_error("synaps_dsp create() failed for " + so_or_mod_id);
        }
        if (api->get_param_count && api->get_param_info) {
            const uint32_t cnt = api->get_param_count(inst_);
            for (uint32_t i = 0; i < cnt; ++i) {
                synaps_dsp_param_info_t info{};
                if (api->get_param_info(inst_, i, &info) == SYNAPS_DSP_OK) {
                    param_index_by_id_[info.id] = i;
                }
            }
        }
    }

    ~DspInstance() {
        if (inst_ && lib_.api() && lib_.api()->destroy) {
            lib_.api()->destroy(inst_);
            inst_ = nullptr;
        }
    }

    void reset(uint64_t seed) {
        if (inst_ && lib_.api() && lib_.api()->reset) {
            lib_.api()->reset(inst_, seed);
        }
    }

    void apply_params(const nlohmann::json& params) {
        if (!inst_ || !lib_.api() || !lib_.api()->set_param || !params.is_object()) {
            return;
        }
        for (auto it = params.begin(); it != params.end(); ++it) {
            if (!it.value().is_number()) continue;
            const float val = it.value().get<float>();
            const auto found = param_index_by_id_.find(it.key());
            if (found != param_index_by_id_.end()) {
                lib_.api()->set_param(inst_, found->second, val);
            } else if (!it.key().empty() && std::all_of(it.key().begin(), it.key().end(), [](unsigned char ch) { return std::isdigit(ch); })) {
                lib_.api()->set_param(inst_, static_cast<uint32_t>(std::stoul(it.key())), val);
            }
        }
    }

    void process_block(
        const float* const* in_ptrs,
        float* const* out_ptrs,
        uint32_t num_frames,
        double sample_rate,
        const synaps_dsp_event_t* events = nullptr,
        uint32_t num_events = 0
    ) {
        if (!inst_ || !lib_.api() || !lib_.api()->process) return;
        synaps_dsp_process_ctx_t ctx{};
        ctx.audio_in = in_ptrs;
        ctx.audio_out = out_ptrs;
        ctx.events = events;
        ctx.num_events = num_events;
        ctx.num_frames = num_frames;
        ctx.sample_rate = sample_rate;
        lib_.api()->process(inst_, &ctx);
    }

private:
    LoadedDspLib lib_;
    void* inst_ = nullptr;
    std::unordered_map<std::string, uint32_t> param_index_by_id_;
};

} // namespace detail

class SynapsDspVoice final : public IVoice {
public:
    std::string id() const override { return "synapsdsp_voice"; }

    void prepare(const RenderContext& ctx, const nlohmann::json& params) override {
        ctx_ = ctx;
        params_ = params;
        const std::string target = params.value("so_path", params.value("module", std::string("deep_kick")));
        note_ = params.value("note", 33);
        velocity_ = params.value("velocity", 112);
        gain_ = params.value("gain", 1.0);
        auto_trigger_ = params.value("auto_trigger", true);

        inst_ = std::make_unique<detail::DspInstance>(target, ctx_.sample_rate, ctx_.block_size);
        inst_->apply_params(params_);
        pending_note_on_ = auto_trigger_;
    }

    void reset(uint64_t seed) override {
        ctx_.seed = seed;
        if (inst_) {
            inst_->reset(seed);
            inst_->apply_params(params_);
        }
        pending_note_on_ = auto_trigger_;
    }

    void render_interleaved(std::vector<float>& out_interleaved, int num_frames) override {
        const int ch = std::max(1, ctx_.channels);
        out_interleaved.assign(static_cast<size_t>(num_frames) * static_cast<size_t>(ch), 0.0f);
        if (!inst_ || num_frames <= 0) return;

        buf_l_.assign(static_cast<size_t>(num_frames), 0.0f);
        buf_r_.assign(static_cast<size_t>(num_frames), 0.0f);
        float* out_ptrs[2] = {buf_l_.data(), buf_r_.data()};

        const synaps_dsp_event_t* ev_ptr = nullptr;
        uint32_t num_ev = 0;
        synaps_dsp_event_t ev{};
        if (pending_note_on_) {
            ev.sample_offset = 0;
            ev.type = SYNAPS_DSP_EVENT_NOTE_ON;
            ev.channel = 0;
            ev.data1 = note_;
            ev.data2 = velocity_;
            ev.value = static_cast<float>(velocity_) / 127.0f;
            ev_ptr = &ev;
            num_ev = 1;
            pending_note_on_ = false;
        }

        inst_->process_block(nullptr, out_ptrs, static_cast<uint32_t>(num_frames), static_cast<double>(ctx_.sample_rate), ev_ptr, num_ev);

        for (int f = 0; f < num_frames; ++f) {
            const float l = static_cast<float>(static_cast<double>(buf_l_[static_cast<size_t>(f)]) * gain_);
            const float r = static_cast<float>(static_cast<double>(buf_r_[static_cast<size_t>(f)]) * gain_);
            for (int c = 0; c < ch; ++c) {
                out_interleaved[static_cast<size_t>(f) * static_cast<size_t>(ch) + static_cast<size_t>(c)] = (c == 0) ? l : r;
            }
        }
    }

private:
    RenderContext ctx_;
    nlohmann::json params_;
    int note_ = 33;
    int velocity_ = 112;
    double gain_ = 1.0;
    bool auto_trigger_ = true;
    bool pending_note_on_ = false;
    std::unique_ptr<detail::DspInstance> inst_;
    std::vector<float> buf_l_;
    std::vector<float> buf_r_;
};

class SynapsDspModifier final : public IModifier {
public:
    std::string id() const override { return "synapsdsp_modifier"; }

    void prepare(const RenderContext& ctx, const nlohmann::json& params) override {
        ctx_ = ctx;
        params_ = params;
        const std::string target = params.value("so_path", params.value("module", std::string("stereo_delay")));
        inst_ = std::make_unique<detail::DspInstance>(target, ctx_.sample_rate, ctx_.block_size);
        inst_->apply_params(params_);
    }

    void reset(uint64_t seed) override {
        if (inst_) {
            inst_->reset(seed);
            inst_->apply_params(params_);
        }
    }

    void process_interleaved(std::vector<float>& io_interleaved, int num_frames) override {
        const int ch = std::max(1, ctx_.channels);
        if (!inst_ || num_frames <= 0) return;

        in_l_.resize(static_cast<size_t>(num_frames));
        in_r_.resize(static_cast<size_t>(num_frames));
        out_l_.assign(static_cast<size_t>(num_frames), 0.0f);
        out_r_.assign(static_cast<size_t>(num_frames), 0.0f);

        for (int f = 0; f < num_frames; ++f) {
            const size_t base = static_cast<size_t>(f) * static_cast<size_t>(ch);
            in_l_[static_cast<size_t>(f)] = (base < io_interleaved.size()) ? io_interleaved[base] : 0.0f;
            in_r_[static_cast<size_t>(f)] = (ch > 1 && (base + 1) < io_interleaved.size()) ? io_interleaved[base + 1] : in_l_[static_cast<size_t>(f)];
        }

        const float* in_ptrs[2] = {in_l_.data(), in_r_.data()};
        float* out_ptrs[2] = {out_l_.data(), out_r_.data()};
        inst_->process_block(in_ptrs, out_ptrs, static_cast<uint32_t>(num_frames), static_cast<double>(ctx_.sample_rate));

        for (int f = 0; f < num_frames; ++f) {
            const size_t base = static_cast<size_t>(f) * static_cast<size_t>(ch);
            if (base < io_interleaved.size()) io_interleaved[base] = out_l_[static_cast<size_t>(f)];
            if (ch > 1 && (base + 1) < io_interleaved.size()) io_interleaved[base + 1] = out_r_[static_cast<size_t>(f)];
        }
    }

private:
    RenderContext ctx_;
    nlohmann::json params_;
    std::unique_ptr<detail::DspInstance> inst_;
    std::vector<float> in_l_, in_r_, out_l_, out_r_;
};

} // namespace synaps::audio
