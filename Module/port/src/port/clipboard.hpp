#pragma once

#include <string>

namespace kw::port
{
bool clipboard_set(const std::string& utf8);
void clipboard_sync_from_ui(const std::string& utf8);

std::string clipboard_get();
} 
