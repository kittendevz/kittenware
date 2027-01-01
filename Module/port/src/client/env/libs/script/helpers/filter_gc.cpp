#include "client/env/libs/script/helpers/filter_gc.hpp"
#include "core/globals.hpp"

#include <lapi.h>
#include <lobject.h>
#include <lstate.h>
#include <ltable.h>
#include <lualib.h>

#include <cmath>
#include <cstring>
#include <string>

namespace FilterGCUtils
{
bool lua_equal_tuff(lua_State* L, int a, int b)
{
    const int ta = lua_type(L, a);
    const int tb = lua_type(L, b);

    if (ta != tb)
        return false;

    if (ta == LUA_TNUMBER)
    {
        const lua_Number na = lua_tonumber(L, a);
        const lua_Number nb = lua_tonumber(L, b);

        if (std::isnan(na) && std::isnan(nb))
            return true;

        return na == nb;
    }

    return lua_equal(L, a, b);
}

bool tableHasKeys(lua_State* L, int tableIndex, int keysIndex)
{
    if (!lua_istable(L, keysIndex))
        return true;

    tableIndex = lua_absindex(L, tableIndex);
    keysIndex = lua_absindex(L, keysIndex);

    lua_pushnil(L);
    while (lua_next(L, keysIndex) != 0)
    {
        lua_pushvalue(L, -1);
        lua_rawget(L, tableIndex);
        const bool hasKey = !lua_isnil(L, -1);
        lua_pop(L, 2);

        if (!hasKey)
        {
            lua_pop(L, 1);
            return false;
        }
    }

    return true;
}

bool tvalue_equal_fast(const TValue* a, const TValue* b)
{
    if (!a || !b)
        return false;
    if (ttype(a) != ttype(b))
        return false;
    switch (ttype(a))
    {
    case LUA_TNIL:
        return true;
    case LUA_TBOOLEAN:
        return bvalue(a) == bvalue(b);
    case LUA_TNUMBER:
    {
        const double na = nvalue(a);
        const double nb = nvalue(b);
        return (na == nb) || (std::isnan(na) && std::isnan(nb));
    }
    case LUA_TSTRING:
        return tsvalue(a) == tsvalue(b);
    case LUA_TLIGHTUSERDATA:
        return pvalue(a) == pvalue(b);
    case LUA_TVECTOR:
    {
        const float* va = vvalue(a);
        const float* vb = vvalue(b);
        auto eqf = [](float x, float y) { return (x == y) || (std::isnan(x) && std::isnan(y)); };
        return eqf(va[0], vb[0]) && eqf(va[1], vb[1]) && eqf(va[2], vb[2]);
    }
    default:
        return gcvalue(a) == gcvalue(b);
    }
}

bool tableHasValues(lua_State* L, int tableIndex, int valuesIndex)
{
    if (!lua_istable(L, valuesIndex))
        return true;

    const TValue* tblObj = luaA_toobject(L, tableIndex);
    if (!tblObj || !ttistable(tblObj))
        return false;
    LuaTable* t = hvalue(tblObj);
    if (!t)
        return false;

    valuesIndex = lua_absindex(L, valuesIndex);
    const int arraySize = t->sizearray;
    const TValue* arr = t->array;
    const int nodeCount = sizenode(t);
    const LuaNode* nodes = t->node;

    lua_pushnil(L);
    while (lua_next(L, valuesIndex) != 0)
    {
        const TValue* wanted = luaA_toobject(L, -1);
        bool found = false;

        if (arr)
        {
            for (int i = 0; i < arraySize; ++i)
            {
                if (!ttisnil(&arr[i]) && tvalue_equal_fast(&arr[i], wanted))
                {
                    found = true;
                    break;
                }
            }
        }

        if (!found && nodes)
        {
            for (int i = 0; i < nodeCount; ++i)
            {
                const TValue* val = &nodes[i].val;
                if (!ttisnil(val) && tvalue_equal_fast(val, wanted))
                {
                    found = true;
                    break;
                }
            }
        }

        lua_pop(L, 1);
        if (!found)
        {
            lua_pop(L, 1); 
            return false;
        }
    }

    return true;
}

bool tableHasKeyValuePairs(lua_State* L, int tableIndex, int pairsIndex)
{
    if (!lua_istable(L, pairsIndex))
        return true;

    tableIndex = lua_absindex(L, tableIndex);
    pairsIndex = lua_absindex(L, pairsIndex);

    lua_pushnil(L);
    while (lua_next(L, pairsIndex) != 0)
    {
        lua_pushvalue(L, -2);
        lua_rawget(L, tableIndex);
        const bool equal = lua_equal_tuff(L, -1, -2);
        lua_pop(L, 2);

        if (!equal)
        {
            lua_pop(L, 1);
            return false;
        }
    }

    return true;
}

bool tableHasMetatable(lua_State* L, int tableIndex, int expectedMT)
{
    if (lua_isnil(L, expectedMT))
        return true;

    const TValue* tblObj = luaA_toobject(L, tableIndex);
    const TValue* mtObj = luaA_toobject(L, expectedMT);
    if (tblObj && ttistable(tblObj) && mtObj && ttistable(mtObj))
        return hvalue(tblObj)->metatable == hvalue(mtObj);

    tableIndex = lua_absindex(L, tableIndex);
    expectedMT = lua_absindex(L, expectedMT);

    if (!lua_getmetatable(L, tableIndex))
        return false;

    const bool equal = lua_equal_tuff(L, -1, expectedMT);
    lua_pop(L, 1);
    return equal;
}

bool tableHasKeyTypes(lua_State* L, int tableIndex, int typesIndex)
{
    if (!lua_istable(L, typesIndex))
        return true;

    tableIndex = lua_absindex(L, tableIndex);
    typesIndex = lua_absindex(L, typesIndex);

    lua_pushnil(L);
    while (lua_next(L, typesIndex) != 0)
    {
        lua_pushvalue(L, -2);
        lua_rawget(L, tableIndex);

        
        if (lua_isstring(L, -2))
        {
            const char* wanted = lua_tostring(L, -2);
            const char* actual = luaL_typename(L, -1);
            if (!wanted || !actual || strcmp(wanted, actual) != 0)
            {
                lua_pop(L, 3);
                return false;
            }
        }

        lua_pop(L, 2);
    }
    return true;
}

bool isExecutorThreadValue(lua_State* L, int idx)
{
    lua_State* thread = lua_tothread(L, idx);
    if (!thread)
        return false;
    return (Shared::ExploitThread && thread == Shared::ExploitThread) ||
           (thread->userdata &&
            (thread->userdata->Script.expired() || thread->userdata->Capabilities == Shared::MaxCapabilities));
}

std::string getFunctionName(lua_State* L, int funcIndex)
{
    funcIndex = lua_absindex(L, funcIndex);

    lua_Debug ar{};
    lua_pushvalue(L, funcIndex);
    if (lua_getinfo(L, -1, "n", &ar) && ar.name)
    {
        std::string result(ar.name);
        lua_pop(L, 1);
        return result;
    }
    lua_pop(L, 1);

    lua_pushvalue(L, funcIndex);
    const char* str = lua_tostring(L, -1);
    std::string result = str ? std::string(str) : "";
    lua_pop(L, 1);
    return result;
}

bool functionHasConstants(lua_State* L, Closure* cl, int constantsIndex)
{
    if (!lua_istable(L, constantsIndex))
        return true;
    if (!cl || cl->isC || !cl->l.p)
        return false;

    Proto* p = cl->l.p;
    const TValue* k = p->k;
    const int sizek = p->sizek;
    constantsIndex = lua_absindex(L, constantsIndex);

    lua_pushnil(L);
    while (lua_next(L, constantsIndex) != 0)
    {
        const TValue* wanted = luaA_toobject(L, -1);
        bool found = false;
        if (k && sizek > 0)
        {
            for (int i = 0; i < sizek; ++i)
            {
                const TValue* kv = &k[i];
                
                if (kv->tt == LUA_TFUNCTION || kv->tt == LUA_TTABLE)
                    continue;
                if (tvalue_equal_fast(kv, wanted))
                {
                    found = true;
                    break;
                }
            }
        }
        lua_pop(L, 1);
        if (!found)
        {
            lua_pop(L, 1); 
            return false;
        }
    }
    return true;
}

bool functionHasUpvalues(lua_State* L, Closure* cl, int upvaluesIndex)
{
    if (!lua_istable(L, upvaluesIndex))
        return true;
    if (!cl || cl->isC)
        return false;

    upvaluesIndex = lua_absindex(L, upvaluesIndex);

    lua_pushnil(L);
    while (lua_next(L, upvaluesIndex) != 0)
    {
        const TValue* wanted = luaA_toobject(L, -1);
        bool found = false;
        for (int i = 0; i < cl->nupvalues; ++i)
        {
            const TValue* uv = &cl->l.uprefs[i];
            if (ttisupval(uv))
            {
                UpVal* u = upvalue(uv);
                if (!u || !u->v)
                    continue;
                uv = u->v;
            }
            if (tvalue_equal_fast(uv, wanted))
            {
                found = true;
                break;
            }
        }
        lua_pop(L, 1);
        if (!found)
        {
            lua_pop(L, 1); 
            return false;
        }
    }
    return true;
}
} 

