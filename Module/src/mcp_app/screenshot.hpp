#pragma once

#include <nlohmann/json.hpp>

#include <string>

namespace Screenshot
{
bool Capture(const std::string& scope, const std::string& outputPath, nlohmann::json& info, std::string& error);
}
