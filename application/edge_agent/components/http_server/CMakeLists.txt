set(FRONTEND_SOURCE_DIR        "${CMAKE_CURRENT_LIST_DIR}/frontend_source")
set(FRONTEND_DIST_HTML_GZ      "${FRONTEND_SOURCE_DIR}/dist-realtime/index.html.gz")
set(FRONTEND_PUBLIC_FAVICON_ICO  "${FRONTEND_SOURCE_DIR}/public/favicon.ico")

if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT EXISTS "${FRONTEND_DIST_HTML_GZ}")
    message(FATAL_ERROR
        "\n"
        "Frontend bundle not found: ${FRONTEND_DIST_HTML_GZ}\n"
        "Build the SolidJS UI before running idf.py build, e.g.:\n"
        "    cd ${FRONTEND_SOURCE_DIR}\n"
        "    pnpm install --frozen-lockfile\n"
        "    pnpm run build:realtime\n")
endif()

idf_component_register(
    SRCS
        "http_server_core.c"
        "http_server_assets.c"
        "http_server_status_api.c"
        "http_server_json.c"
        "http_server_qwen_api.c"
        "http_server_skill_api.c"
        "http_server_cli_api.c"
        "http_server_qwen_tls.c"
    INCLUDE_DIRS
        "include"
    EMBED_FILES
        "${FRONTEND_DIST_HTML_GZ}"
        "${FRONTEND_PUBLIC_FAVICON_ICO}"
    REQUIRES
        app_config esp_http_server heap
    PRIV_REQUIRES
        qwen_realtime engine skill_registry esp_timer esp_https_server mbedtls nvs_flash wifi_manager s31_json
)

# Rebuild the component whenever the bundled UI asset changes on disk.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${FRONTEND_DIST_HTML_GZ}")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE S31_WAVE4=1)
endif()
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-missing-field-initializers)
