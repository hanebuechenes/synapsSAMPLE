#pragma once

#include <string>

namespace synaps::post {

int run_post_process(const std::string& raw_run_dir_str,
                     const std::string& proc_cfg_path_str,
                     std::string (*now_iso_fn)());

} // namespace synaps::post
