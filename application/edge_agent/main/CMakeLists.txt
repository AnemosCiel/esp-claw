if(CONFIG_QWEN_REALTIME_ONLY)
    set(app_sources realtime_main.c)
else()
    set(app_sources main.c app_fs.c edge_agent_version.c)
endif()

idf_component_register(
    SRCS ${app_sources}
    INCLUDE_DIRS "."
)
