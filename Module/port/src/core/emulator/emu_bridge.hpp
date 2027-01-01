#pragma once

#include "core/emulator/emu_api.hpp"

namespace EmuBridge
{

void Attach(const kittenware::emu_api::Api* api);

const kittenware::emu_api::Api* Api();

} 
