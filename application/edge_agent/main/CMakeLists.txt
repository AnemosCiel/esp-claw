if(CONFIG_QWEN_REALTIME_ONLY)
    set(core_paths "${CMAKE_CURRENT_LIST_DIR}/../../../components/claw_modules/claw_core")
    set(app_sources realtime_main.c realtime_lua_cli.c realtime_control.c realtime_lua_commands.c
        realtime_control_platform.c s31_runtime.c
        "${core_paths}/src/claw_paths.c")
else()
    set(app_sources main.c app_fs.c edge_agent_version.c)
endif()

idf_component_register(
    SRCS ${app_sources}
    INCLUDE_DIRS "."
)

if(CONFIG_QWEN_REALTIME_ONLY)
    target_include_directories(${COMPONENT_LIB} PRIVATE
        "${core_paths}/include" "../components/qwen_realtime/lua")
endif()
