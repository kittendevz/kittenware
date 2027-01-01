#pragma once

#include <cstdint>
#include <string>

namespace ControlServer
{
void Initialize();
void UpdateSession(const std::string& username, uint64_t placeId, const std::string& jobId);
}
