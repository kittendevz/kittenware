#pragma once

#include <string>

namespace UpdateCheck
{
void CheckAsync();
bool IsChecking();
bool UpdateAvailable();
std::string StatusText();
std::string LatestTag();
std::string ReleasesUrl();
}
