cmake_minimum_required(VERSION 3.16)
project(kittenware_core LANGUAGES C CXX)

# cmake is just a shell script that went to college.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(KITTENWARE_VERSION "" CACHE STRING "kittenware version string")
if(KITTENWARE_VERSION STREQUAL "" OR KITTENWARE_VERSION STREQUAL "v1.0.0 [Sober]"
   OR (NOT KITTENWARE_VERSION_AUTO STREQUAL "" AND KITTENWARE_VERSION STREQUAL KITTENWARE_VERSION_AUTO))
  set(_kw_branch "dev")
  find_package(Git QUIET)
  if(GIT_FOUND)
    execute_process(
      COMMAND "${GIT_EXECUTABLE}" -C "${CMAKE_CURRENT_SOURCE_DIR}" rev-parse --abbrev-ref HEAD
      OUTPUT_VARIABLE _kw_git_branch
      OUTPUT_STRIP_TRAILING_WHITESPACE
      ERROR_QUIET
    )
    if(_kw_git_branch STREQUAL "main" OR _kw_git_branch STREQUAL "dev")
      set(_kw_branch "${_kw_git_branch}")
    endif()
  endif()
  set(_kw_auto_version "v1.0.2 [${_kw_branch}]")
  set(KITTENWARE_VERSION "${_kw_auto_version}" CACHE STRING "kittenware version string" FORCE)
  set(KITTENWARE_VERSION_AUTO "${_kw_auto_version}" CACHE INTERNAL "" FORCE)
else()
  set(KITTENWARE_VERSION_AUTO "" CACHE INTERNAL "" FORCE)
endif()

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(KW_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src)

enable_testing()
set(LUAU_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/luau)

file(GLOB LUAU_COMPILER_SRC
  ${LUAU_DIR}/Ast/src/*.cpp
  ${LUAU_DIR}/Bytecode/src/*.cpp
  ${LUAU_DIR}/Common/src/*.cpp
  ${LUAU_DIR}/Compiler/src/*.cpp
)
add_library(luau_compiler STATIC ${LUAU_COMPILER_SRC})
target_include_directories(luau_compiler SYSTEM PUBLIC
  ${LUAU_DIR}/Common/include ${LUAU_DIR}/Ast/src ${LUAU_DIR}/Bytecode/include ${LUAU_DIR}/Compiler/include
)
target_compile_options(luau_compiler PRIVATE -fvisibility=hidden -w)

set(PORT_SRC ${CMAKE_CURRENT_SOURCE_DIR}/port/src)
set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/proton/imgui)
find_package(PkgConfig REQUIRED)
pkg_check_modules(DBUS REQUIRED IMPORTED_TARGET dbus-1)
pkg_check_modules(ZLIB REQUIRED IMPORTED_TARGET zlib)
pkg_check_modules(X11_HEADERS REQUIRED IMPORTED_TARGET x11)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
find_package(Threads REQUIRED)

add_executable(kittenware_ui
  ${CMAKE_CURRENT_SOURCE_DIR}/src/ui_app/main.cpp
  ${PORT_SRC}/port/keymap.cpp
  ${PORT_SRC}/port/instance_registry.cpp
)
target_include_directories(kittenware_ui PRIVATE ${PORT_SRC} ${IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/third_party ${CMAKE_CURRENT_SOURCE_DIR}/third_party/proton)
target_compile_definitions(kittenware_ui PRIVATE KITTENWARE_VERSION="${KITTENWARE_VERSION}")
target_compile_options(kittenware_ui PRIVATE -fvisibility=hidden -Wall -Wextra)
target_link_libraries(kittenware_ui PRIVATE PkgConfig::SDL3 Threads::Threads)
set_target_properties(kittenware_ui PROPERTIES
  OUTPUT_NAME kittenware-ui
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)

add_executable(kittenware_mcp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/mcp_app/main.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/src/mcp_app/screenshot.cpp
  ${PORT_SRC}/port/instance_registry.cpp
)
target_include_directories(kittenware_mcp PRIVATE
  ${PORT_SRC}
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/proton
  ${CMAKE_CURRENT_SOURCE_DIR}/src/mcp_app
  ${X11_HEADERS_INCLUDE_DIRS}
)
target_compile_definitions(kittenware_mcp PRIVATE KITTENWARE_VERSION="${KITTENWARE_VERSION}")
target_compile_options(kittenware_mcp PRIVATE -fvisibility=hidden -Wall -Wextra)
target_link_libraries(kittenware_mcp PRIVATE Threads::Threads PkgConfig::DBUS PkgConfig::ZLIB ${CMAKE_DL_LIBS})
set_target_properties(kittenware_mcp PROPERTIES
  OUTPUT_NAME kittenware-mcp
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)

add_executable(kittenware_offset_test ${CMAKE_CURRENT_SOURCE_DIR}/tests/offset_table_test.cpp)
target_include_directories(kittenware_offset_test PRIVATE ${PORT_SRC})
target_compile_options(kittenware_offset_test PRIVATE -fvisibility=hidden -Wall -Wextra)
set_target_properties(kittenware_offset_test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)
add_test(NAME offset_table COMMAND kittenware_offset_test)

add_executable(kittenware_update_install_test
  ${CMAKE_CURRENT_SOURCE_DIR}/tests/update_install_test.cpp
  ${PORT_SRC}/core/update/update_install.cpp
)
target_include_directories(kittenware_update_install_test PRIVATE ${PORT_SRC})
target_compile_options(kittenware_update_install_test PRIVATE -fvisibility=hidden -Wall -Wextra)
target_link_libraries(kittenware_update_install_test PRIVATE PkgConfig::ZLIB)
add_test(NAME update_install COMMAND kittenware_update_install_test)

add_executable(kittenware_instance_registry_test
  ${CMAKE_CURRENT_SOURCE_DIR}/tests/instance_registry_test.cpp
  ${PORT_SRC}/port/instance_registry.cpp
)
target_include_directories(kittenware_instance_registry_test PRIVATE
  ${PORT_SRC}
  ${CMAKE_CURRENT_SOURCE_DIR}/third_party/proton
)
target_compile_options(kittenware_instance_registry_test PRIVATE -fvisibility=hidden -Wall -Wextra)
set_target_properties(kittenware_instance_registry_test PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}
)
add_test(NAME instance_registry COMMAND kittenware_instance_registry_test)
add_test(NAME module_symbols
  COMMAND python3 ${CMAKE_CURRENT_SOURCE_DIR}/../tests/module_symbols_test.py $<TARGET_FILE:kittenware_core>
)

add_library(kittenware_platform STATIC
  ${PORT_SRC}/port/hook.cpp
  ${PORT_SRC}/port/dl_watch.cpp
  ${PORT_SRC}/port/keymap.cpp
  ${PORT_SRC}/port/wl_input.cpp
  ${PORT_SRC}/port/wl_clipboard.cpp
  ${PORT_SRC}/port/proto/ext-data-control-v1.c
  ${PORT_SRC}/port/standalone_ui.cpp
  ${PORT_SRC}/port/notify.cpp
  ${PORT_SRC}/port/paths.cpp
  ${PORT_SRC}/port/instance_registry.cpp
  ${PORT_SRC}/port/overlay_boot.cpp
  ${IMGUI_DIR}/imgui.cpp
  ${IMGUI_DIR}/imgui_draw.cpp
  ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
)
target_include_directories(kittenware_platform PUBLIC ${PORT_SRC} ${IMGUI_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/third_party/proton)
target_compile_options(kittenware_platform PRIVATE -fvisibility=hidden)
target_link_libraries(kittenware_platform PUBLIC PkgConfig::DBUS PkgConfig::WAYLAND_CLIENT ${CMAKE_DL_LIBS})

set(PROTON_TP ${CMAKE_CURRENT_SOURCE_DIR}/third_party/proton)
file(GLOB_RECURSE KITTENWARE_PORT_SRC CONFIGURE_DEPENDS ${PORT_SRC}/*.cpp)
foreach(f hook dl_watch keymap wl_input wl_clipboard standalone_ui notify paths overlay_boot instance_registry)
  list(REMOVE_ITEM KITTENWARE_PORT_SRC ${PORT_SRC}/port/${f}.cpp)
endforeach()
file(GLOB CPR_SRC ${PROTON_TP}/cpr/src/*.cpp)
file(GLOB LUAU_VM_SRC ${LUAU_DIR}/VM/src/*.cpp)
find_package(CURL REQUIRED)
pkg_check_modules(ZSTD REQUIRED IMPORTED_TARGET libzstd)

add_library(luau_vm STATIC ${LUAU_VM_SRC})
target_include_directories(luau_vm SYSTEM PUBLIC ${LUAU_DIR}/VM/include ${LUAU_DIR}/VM/src ${LUAU_DIR}/Common/include ${LUAU_DIR})
target_compile_options(luau_vm PRIVATE -fvisibility=hidden -w)
target_compile_definitions(luau_vm PRIVATE LUAU_VM_INTERNAL_OPCODES=1)

set(KITTENWARE_RVAS_REAL ${PORT_SRC}/core/roblox/offsets/android_rvas.hpp)
set(KITTENWARE_RVAS_STAGED ${CMAKE_CURRENT_SOURCE_DIR}/../kittenware/android_rvas.hpp)
set(KITTENWARE_RVAS_FWD_DIR ${CMAKE_BINARY_DIR}/rvas_fwd)
if(NOT EXISTS ${KITTENWARE_RVAS_REAL})
  if(NOT EXISTS ${KITTENWARE_RVAS_STAGED})
    message(FATAL_ERROR "android_rvas.hpp not found (looked in ${KITTENWARE_RVAS_REAL} and ${KITTENWARE_RVAS_STAGED})")
  endif()
  file(WRITE ${KITTENWARE_RVAS_FWD_DIR}/core/roblox/offsets/android_rvas.hpp
       "#pragma once\n#include \"${KITTENWARE_RVAS_STAGED}\"\n")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${KITTENWARE_RVAS_STAGED})
endif()

file(READ ${PROTON_TP}/imgui/addons/TextEditor.cpp KITTENWARE_TE)
string(REPLACE "#include <excpt.h>" "#include \"port/seh.hpp\"" KITTENWARE_TE "${KITTENWARE_TE}")
string(REPLACE "__try" "KW_TRY" KITTENWARE_TE "${KITTENWARE_TE}")
string(REPLACE "__except (EXCEPTION_EXECUTE_HANDLER)" "KW_EXCEPT" KITTENWARE_TE "${KITTENWARE_TE}")
string(REPLACE "#include \"TextEditor.h\"" "#include \"${PROTON_TP}/imgui/addons/TextEditor.h\"" KITTENWARE_TE "${KITTENWARE_TE}")
string(REPLACE "#include \"../imgui.h\"" "#include \"${PROTON_TP}/imgui/imgui.h\"" KITTENWARE_TE "${KITTENWARE_TE}")
file(WRITE ${CMAKE_BINARY_DIR}/gen/TextEditor_linux.cpp "${KITTENWARE_TE}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${PROTON_TP}/imgui/addons/TextEditor.cpp)

add_library(kittenware_port STATIC ${KITTENWARE_PORT_SRC} ${CPR_SRC} ${CMAKE_BINARY_DIR}/gen/TextEditor_linux.cpp)
target_include_directories(kittenware_port BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/port/compat)
target_include_directories(kittenware_port PRIVATE
  ${PORT_SRC} ${KITTENWARE_RVAS_FWD_DIR} ${KW_SRC} ${CMAKE_CURRENT_SOURCE_DIR}/third_party ${LUAU_DIR}
  ${PROTON_TP}/cpr/include ${PROTON_TP}/zstd/include ${PROTON_TP}/nlohmann ${PROTON_TP}
)
target_compile_definitions(kittenware_port PRIVATE KITTENWARE_VERSION="${KITTENWARE_VERSION}" CURL_STATICLIB_NOT_USED)
target_compile_options(kittenware_port PRIVATE -fvisibility=hidden -w)
target_link_libraries(kittenware_port PUBLIC kittenware_platform luau_vm luau_compiler CURL::libcurl PkgConfig::ZSTD PkgConfig::ZLIB)

add_library(kittenware_core SHARED
  ${KW_SRC}/platform/linux_entry.cpp
  ${KW_SRC}/platform/overlay_probe.cpp
  ${KW_SRC}/platform/rbx_module.cpp
  ${KW_SRC}/platform/mem_patch.cpp
  ${KW_SRC}/platform/reexec_guard.cpp
  ${KW_SRC}/vm/luau_bridge.cpp
)

target_include_directories(kittenware_core PRIVATE ${KW_SRC})

target_compile_options(kittenware_core PRIVATE
  -m64 -fno-plt -fvisibility=hidden -Wall -Wextra
)

target_link_libraries(kittenware_core PRIVATE -Wl,--whole-archive kittenware_port -Wl,--no-whole-archive luau_compiler kittenware_platform ${CMAKE_DL_LIBS} Threads::Threads)

set(TOVEK_FETCH ${CMAKE_CURRENT_SOURCE_DIR}/fetch-tovek.sh)
execute_process(COMMAND bash ${TOVEK_FETCH} ${CMAKE_BINARY_DIR} RESULT_VARIABLE TOVEK_FETCH_RESULT)
if(NOT TOVEK_FETCH_RESULT EQUAL 0)
  message(FATAL_ERROR "Could not fetch the Tovek decompiler")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${TOVEK_FETCH})

set_target_properties(kittenware_core PROPERTIES
  OUTPUT_NAME roblox_module
  PREFIX "lib"
)
