#pragma once

#include <string>

namespace UpdateCheck
{
void CheckAsync();
bool IsChecking();
bool UpdateAvailable();
bool InstallAvailable();
bool IsInstalling();
bool RestartRequired();
bool InstallFailed();
void InstallAsync();
std::string StatusText();
std::string LatestTag();
std::string ReleasesUrl();
} // namespace UpdateCheck
