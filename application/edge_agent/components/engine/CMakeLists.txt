# The generic application retains its upstream Lua stack.
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_QWEN_REALTIME_ONLY)
    idf_component_register(
        SRCS "vm/engine_vm.c" "fleet/engine_fleet.c" "oneshot/engine_voice.c"
             "caps/engine_caps.c" "safety/engine_safety.c" "safety/engine_workers.c"
        INCLUDE_DIRS "include"
        PRIV_INCLUDE_DIRS "."
        # The manifest adds Lua after sdkconfig selects the dedicated app.
        PRIV_REQUIRES esp_timer esp_system
    )
    if(NOT CMAKE_BUILD_EARLY_EXPANSION AND CONFIG_QWEN_REALTIME_ONLY)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE S31_WAVE4=1)
    endif()
else()
    idf_component_register()
endif()
