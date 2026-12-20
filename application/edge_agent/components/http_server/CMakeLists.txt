set(FRONTEND_SOURCE_DIR        "${CMAKE_CURRENT_LIST_DIR}/frontend_source")
if(CONFIG_QWEN_REALTIME_ONLY)
    set(frontend_dist "dist-realtime")
    set(frontend_build "build:realtime")
else()
    set(frontend_dist "dist")
    set(frontend_build "build")
endif()
set(FRONTEND_DIST_HTML_GZ      "${FRONTEND_SOURCE_DIR}/${frontend_dist}/index.html.gz")
set(FRONTEND_PUBLIC_FAVICON_ICO  "${FRONTEND_SOURCE_DIR}/public/favicon.ico")

if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT EXISTS "${FRONTEND_DIST_HTML_GZ}")
    message(FATAL_ERROR
        "\n"
        "Frontend bundle not found: ${FRONTEND_DIST_HTML_GZ}\n"
        "Build the SolidJS UI before running idf.py build, e.g.:\n"
        "    cd ${FRONTEND_SOURCE_DIR}\n"
        "    pnpm install --frozen-lockfile\n"
        "    pnpm run ${frontend_build}\n")
endif()

set(http_server_srcs
    "http_server_core.c"
    "http_server_assets.c"
    "http_server_status_api.c"
    "http_server_json.c"
)

# Legacy dependencies are conditional in the component manifest. The initial
# IDF requirements pass runs before sdkconfig is available.
set(http_server_requires app_config esp_http_server heap)
if(NOT CONFIG_QWEN_REALTIME_ONLY)
    list(APPEND http_server_srcs
        "http_server_capabilities_api.c"
        "http_server_config_api.c"
        "http_server_lua_modules_api.c"
        "http_server_files_api.c"
        "http_server_wechat_api.c"
        "http_server_webim_api.c"
        "http_server_webim_sessions.c"
        "http_server_utils.c"
    )
endif()

set(http_server_private_requires qwen_realtime)
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_QWEN_REALTIME)
    list(APPEND http_server_private_requires esp_https_server mbedtls nvs_flash wifi_manager s31_json)
endif()
if(CONFIG_QWEN_REALTIME)
    list(APPEND http_server_srcs "http_server_qwen_api.c" "http_server_qwen_tls.c")
endif()

if(NOT CONFIG_QWEN_REALTIME_ONLY AND CONFIG_APP_CLAW_LUA_MODULE_HTTP_SERVER)
    list(APPEND http_server_srcs "http_server_lua_app_api.c")
    list(APPEND http_server_requires lua_module_http_server)
endif()

idf_component_register(
    SRCS
        ${http_server_srcs}
    INCLUDE_DIRS
        "include"
    EMBED_FILES
        "${FRONTEND_DIST_HTML_GZ}"
        "${FRONTEND_PUBLIC_FAVICON_ICO}"
    REQUIRES
        ${http_server_requires}
    PRIV_REQUIRES
        ${http_server_private_requires}
)

# Rebuild the component whenever the bundled UI asset changes on disk.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${FRONTEND_DIST_HTML_GZ}")

if(CONFIG_QWEN_REALTIME_ONLY AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE S31_WAVE4=1)
endif()
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
