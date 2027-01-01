#pragma once

#include <cstdint>

namespace kw::offsets
{
inline constexpr uintptr_t kUnset = UINTPTR_MAX;

inline constexpr bool is_set(uintptr_t rva)
{
    return rva != kUnset && rva != 0;
}

namespace build
{
inline constexpr const char* Target = "libroblox.so (Android x86-64)";
inline constexpr const char* Version = "2.750.0.2046";
inline constexpr const char* GnuBuildId = "13370089d386084707905b264a71676e09fdd532";
inline constexpr const char* Sha256 = "606787840e852fcaf8d5707cb1c882246d66036a776ed616841c75f75233343d";
}

namespace verified
{
inline constexpr uintptr_t WaitingHybridScriptsJobCtor = 0x236EB6A;
inline constexpr uintptr_t WaitingHybridScriptsJobVtable = 0x70458D0;
inline constexpr uintptr_t WaitingHybridScriptsJobVtableSymbol = 0x70458C0;
inline constexpr uintptr_t WaitingHybridScriptsJobTypeinfo = 0x7045920;

inline constexpr uintptr_t WhsjStepSlot = 9;
inline constexpr uintptr_t WhsjStepFn = 0x258A5FE;

inline constexpr uintptr_t RawScheduler = 0x7ABF738;
inline constexpr uintptr_t RawSchedulerGuard = 0x7ABF740;
inline constexpr uintptr_t TaskSchedulerCtor = 0x20C25A8;
inline constexpr uintptr_t TaskSchedulerAllocSize = 0x230;

inline constexpr uintptr_t DataModelVtable = 0x6F8DC30;

inline constexpr uintptr_t Luau_Load = 0x245547A;
inline constexpr uintptr_t LuaD_rawrunprotected = 0x236391A;
inline constexpr uintptr_t Lua_resume = 0x245B857;
inline constexpr uintptr_t Luau_Execute = 0x245BAE3;
inline constexpr uintptr_t Luau_ExecuteNormal = 0x353E836;
inline constexpr uintptr_t Luau_ExecuteSingleStep = 0x35380A4;

namespace layout
{
inline constexpr uintptr_t LuaState_SingleStep = 0x4;
inline constexpr uintptr_t TaskScheduler_JobsBegin = 0xD0;
inline constexpr uintptr_t TaskScheduler_JobsEnd = 0xD8;
inline constexpr uintptr_t TaskScheduler_JobStride = 0x10;
inline constexpr uintptr_t DataModelJob_DataModel = 0x188;
}

namespace anchor_strings
{
inline constexpr uintptr_t WaitingHybridScriptsJob = 0x2392BD;
}
}

namespace stale_2749
{
inline constexpr uintptr_t RawScheduler = 0x783C8B8;
inline constexpr uintptr_t RawSchedulerGuard = 0x783C8C0;
inline constexpr uintptr_t TaskSchedulerCtor = 0x2062F9E;

inline constexpr uintptr_t Luau_Load = 0x23FC8A8;
inline constexpr uintptr_t Luau_Execute = 0x2402F32;
inline constexpr uintptr_t Luau_ExecuteNormal = 0x34425DB;
inline constexpr uintptr_t Luau_ExecuteSingleStep = 0x343BE19;
inline constexpr uintptr_t LuaD_throw = 0x27FF1D8;
inline constexpr uintptr_t LuaD_rawrunprotected = 0x230A1EC;
inline constexpr uintptr_t Lua_resume = 0x2402C8C;
inline constexpr uintptr_t Lua_yield = 0x4580F5B;

inline constexpr uintptr_t Task_Synchronize = 0x456A39A;
inline constexpr uintptr_t Task_Desynchronize = 0x456A538;

inline constexpr uintptr_t IdentityTlsDescriptor = 0x7241168;
inline constexpr uintptr_t IdentityTlsGet = 0x2C3FC80;

namespace layout
{
inline constexpr uintptr_t TaskScheduler_JobsBegin = 0xD0;
inline constexpr uintptr_t TaskScheduler_JobsEnd = 0xD8;
inline constexpr uintptr_t TaskScheduler_JobStride = 0x10;
inline constexpr uintptr_t DataModelJob_DataModel = 0x188;
inline constexpr uintptr_t WhsjScriptContext = 0x1B0;
inline constexpr uintptr_t DataModel_InstanceSubobject = 0x1F0;
inline constexpr uintptr_t DataModel_WeakThisPtr = 0x1F8;
inline constexpr uintptr_t LuaState_SingleStep = 0x5;
inline constexpr uintptr_t TaskScheduler_InFlightCondition = 0x120;
}

namespace anchor_strings
{
inline constexpr uintptr_t TaskDeferReentrancy = 0x3CECD9;
inline constexpr uintptr_t StackOverflowFmt = 0x23193D;
inline constexpr uintptr_t NotEnoughMemory = 0x28A27E;
inline constexpr uintptr_t LoadstringRobloxScript = 0x31F56F;
}
}

namespace pending
{
inline constexpr uintptr_t FakeDataModelPointer = kUnset;

inline constexpr uintptr_t TaskDefer = kUnset;

inline constexpr uintptr_t IdentityPtr = kUnset;
inline constexpr uintptr_t GetCapabilities = kUnset;

inline constexpr uintptr_t ScriptContext_DataModel = kUnset;
}
}
