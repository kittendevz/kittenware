#pragma once

#include <string>
#include <vector>

namespace UpdateInstall
{
const std::vector<std::string>& RuntimeFiles();

bool Sha256File(const std::string& path, std::string& hex, std::string& error);
std::string Sha256Hex(const void* data, size_t size);

bool ExtractArchive(const std::string& archivePath, const std::string& stageDir,
                    std::vector<std::string>& extracted, std::string& error);
bool InstallFiles(const std::string& stageDir, const std::string& installDir,
                  const std::vector<std::string>& files, std::string& error);
} // namespace UpdateInstall
