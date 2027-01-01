
#include <lua.h>

extern "C" void kittenware_native_push_message(lua_State* L, const char* msg)
{
    lua_pushstring(L, msg ? msg : "native error");
}
