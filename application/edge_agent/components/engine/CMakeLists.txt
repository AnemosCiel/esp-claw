# The generic application retains its upstream Lua stack.
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_QWEN_REALTIME_ONLY)
    idf_component_register(
        SRCS "vm/engine_vm.c" "fleet/engine_fleet.c" "oneshot/engine_voice.c"
             "caps/claw_lua_api.c" "caps/skill_header.c" "caps/lua_core.c" "safety/engine_safety.c" "safety/engine_workers.c"
        INCLUDE_DIRS "include"
        PRIV_INCLUDE_DIRS "."
        # The manifest adds Lua after sdkconfig selects the dedicated app.
        REQUIRES s31_json
        PRIV_REQUIRES esp_timer esp_system data_store esp_wifi esp_netif
    )
else()
    idf_component_register()
endif()
