#pragma once

#include <string>

namespace synaps::export_pack {

int run_export_pack(const std::string& proc_run_dir_str,
                    const std::string& export_cfg_path_str,
                    std::string (*now_iso_fn)());

} // namespace synaps::export_pack
