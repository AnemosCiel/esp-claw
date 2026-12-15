if(CONFIG_QWEN_REALTIME_ONLY)
    idf_component_register()
    return()
endif()

idf_component_register(
    SRCS
        "cmd_wifi.c"
    INCLUDE_DIRS
        "."
    PRIV_REQUIRES
        console
        app_config
        wifi_manager
)
