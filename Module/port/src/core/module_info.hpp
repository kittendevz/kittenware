#pragma once

#include "core/roblox/security/xorstr.hpp"

#ifndef KITTENWARE_VERSION
#define KITTENWARE_VERSION "1.5"
#endif

namespace ProductInfo
{

inline const char* ExecutorName = XORSTR_STATIC("kittenware");
inline constexpr const char* Version = KITTENWARE_VERSION;

#ifdef __linux__

inline constexpr const char* DecompilerFileName = "decompiler-linux";
inline constexpr const wchar_t* DecompilerFileNameW = L"decompiler-linux";
#else
inline constexpr const char* DecompilerFileName = "decompiler.exe";
inline constexpr const wchar_t* DecompilerFileNameW = L"decompiler.exe";
#endif


inline const char* ExecutorUserAgent = XORSTR_STATIC("kittenware/1.0");
inline const char* FingerprintHeader = XORSTR_STATIC("kittenware-Fingerprint");
inline const char* UserIdentifierHeader = XORSTR_STATIC("kittenware-User-Identifier");

inline constexpr const char* DecompilerUrl = "http://127.0.0.1:3000/decompile/raw";
inline constexpr const char* DecompilerProbeUrl = "http://127.0.0.1:3000/";

inline const char* HiddenGuiName = XORSTR_STATIC("kittenwareHiddenGui");
inline constexpr const char* AutoExecSubdir = "autoexec";
} 
