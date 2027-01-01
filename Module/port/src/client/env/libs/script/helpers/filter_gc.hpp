#pragma once

#include <lstate.h>

#include <string>

namespace FilterGCUtils
{
bool lua_equal_tuff(lua_State* L, int a, int b);
bool tableHasKeys(lua_State* L, int tableIndex, int keysIndex);
bool tableHasValues(lua_State* L, int tableIndex, int valuesIndex);
bool tableHasKeyValuePairs(lua_State* L, int tableIndex, int pairsIndex);
bool tableHasMetatable(lua_State* L, int tableIndex, int expectedMT);
bool tableHasKeyTypes(lua_State* L, int tableIndex, int typesIndex);
bool isExecutorThreadValue(lua_State* L, int idx);
std::string getFunctionName(lua_State* L, int funcIndex);
bool functionHasConstants(lua_State* L, Closure* cl, int constantsIndex);
bool functionHasUpvalues(lua_State* L, Closure* cl, int upvaluesIndex);
} // namespace FilterGCUtils
