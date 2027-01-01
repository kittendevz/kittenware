#pragma once

#include <string>

namespace kw::port
{

const std::string& data_dir();
const std::string& settings_dir();

std::string data_path(const char* name);
std::string settings_path(const char* name);

bool make_dirs(const std::string& path);
bool file_exists(const std::string& path);

std::string content_dir();
} 
