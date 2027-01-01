#pragma once
#include <cstdint>

namespace kw::offsets::luau_vm
{
inline constexpr uintptr_t OpcodeDecode = 0x7A6228;
inline constexpr uintptr_t OpcodeCanonical = 0x7A6328;
inline constexpr uintptr_t GetOpLength = 0x2456596;
inline constexpr uintptr_t LoadVersionCheck = 0x3533B20;
inline constexpr int BytecodeVersionMin = 3;
inline constexpr int BytecodeVersionMax = 14;
inline constexpr int TypeVersionMin = 1;
inline constexpr int TypeVersionMax = 3;

inline constexpr uintptr_t LuaO_NilObject = 0x7A6010;
inline constexpr uintptr_t LuaH_DummyNode = 0x7A69B8;
inline constexpr uintptr_t LuaF_FreeProto = 0x24C330F;
inline constexpr uintptr_t Luau_Execute = 0x245BAE3;
inline constexpr uintptr_t LuaD_PCall = 0x24566CD;
inline constexpr uintptr_t F_Call = 0x352F5F6;
inline constexpr uintptr_t Lua_Resume = 0x245B857;
inline constexpr uintptr_t LuaC_Step = 0x23689A6;
inline constexpr uintptr_t LuaC_FullGC = 0x353244B;
inline constexpr uintptr_t SaltedInterningFlag = 0x74C0550;
inline constexpr uintptr_t LuaD_Throw = 0x2847C0E;
inline constexpr uintptr_t IdentityTlsGet = 0x2C88C00;
inline constexpr uintptr_t IdentityTlsKey = 0x74B72A8;
}
