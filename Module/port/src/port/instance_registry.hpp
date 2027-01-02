#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace kw::port::instance_registry
{
struct Instance
{
    std::string id;
    std::string uiSocket;
    std::string token;
    std::string version;
    std::string username;
    std::string jobId;
    std::string profileId;
    std::string profileHome;
    uint32_t pid = 0;
    uint32_t hostPid = 0;
    uint16_t port = 0;
    uint64_t placeId = 0;
    uint64_t createdMs = 0;
    uint64_t lastSeenMs = 0;
};

bool ValidId(const std::string& id);
std::string GenerateId();
const std::string& CurrentInstanceId();
std::string UiSocketPath(const std::string& dataDir, const std::string& id);
std::filesystem::path InstancesDir(const std::string& dataDir);
std::filesystem::path RecordPath(const std::string& dataDir, const std::string& id);
uint64_t NowMs();
bool Write(const std::string& dataDir, const Instance& instance);
bool ReadFile(const std::filesystem::path& path, Instance& out);
std::vector<Instance> List(const std::string& dataDir, uint64_t maxAgeMs = 10000);
void Remove(const std::string& dataDir, const std::string& id);
std::string DisplayLabel(const Instance& instance);
} // namespace kw::port::instance_registry
