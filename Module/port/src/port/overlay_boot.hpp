#pragma once

#include <string>

namespace kw::port
{
struct BootReport
{
    bool input = false;
    std::string inputError;
};
BootReport boot_platform_backends();
} // namespace kw::port
