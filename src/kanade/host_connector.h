#pragma once

#include <nlohmann/json.hpp>
#include <string_view>

namespace kanade::host_connector {
  // Only expose these results through the authenticated local managed API.
  nlohmann::json status();
  nlohmann::json action(std::string_view name, const nlohmann::json &body);
  void start();
  void stop();
  void settings_changed();
}
