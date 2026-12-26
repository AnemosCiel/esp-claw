# Both the dumper and all consumers must use the same 5.4 bytecode ABI.
if(CMAKE_BUILD_EARLY_EXPANSION)
    idf_component_register()
    return()
endif()

include(FetchContent)
FetchContent_Declare(lua54
    URL https://www.lua.org/ftp/lua-5.4.9.tar.gz
    URL_HASH SHA256=2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(lua54)
set(src "${lua54_SOURCE_DIR}/src")

# Upstream luaconf.h sets this unconditionally. Configure the build copy only.
file(READ "${src}/luaconf.h" conf)
string(REGEX REPLACE "#define LUA_32BITS[ \t]+0" "#define LUA_32BITS 1" conf "${conf}")
file(CONFIGURE OUTPUT "${src}/luaconf.h" CONTENT "${conf}" @ONLY)

set(core lapi lauxlib lbaselib lcode lctype ldebug ldo ldump lfunc lgc llex
    lmathlib lmem lobject lopcodes lparser lstate lstring lstrlib ltable
    ltablib ltm lundump lvm lzio)
list(TRANSFORM core PREPEND "${src}/")
list(TRANSFORM core APPEND ".c")
idf_component_register(SRCS ${core} INCLUDE_DIRS "${src}")
target_compile_definitions(${COMPONENT_LIB} PRIVATE LUAI_MAXCCALLS=32)
