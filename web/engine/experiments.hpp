#pragma once

#include <toml.hpp>
#include <string>

namespace tickforge::web {
toml::table compare(const std::string& recording, const std::string& config, const std::string& assumptions);
toml::table optimize(const std::string& train, const std::string& test, const std::string& config,
                     const std::string& search);
} // namespace tickforge::web
