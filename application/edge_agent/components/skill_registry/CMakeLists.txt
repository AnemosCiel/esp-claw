# Keep the legacy application independent of the S31 engine and DATA layout.
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_QWEN_REALTIME_ONLY)
    idf_component_register(
        SRCS "skill_registry.c" "manifest.c"
        INCLUDE_DIRS "include"
        PRIV_REQUIRES engine data_store s31_json
    )
else()
    idf_component_register()
endif()
