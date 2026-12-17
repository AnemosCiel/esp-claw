# IDF resolves component dependencies before sdkconfig is available.
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_QWEN_REALTIME)
    idf_component_register(
        SRC_DIRS "." "audio" "net" "config"
        INCLUDE_DIRS "include" "config"
        PRIV_INCLUDE_DIRS "." "audio" "net" "../../boards/espressif/esp32_s31_coreboard1"
        PRIV_REQUIRES fatfs esp_partition wear_levelling nvs_flash esp_timer esp_event esp_netif esp_wifi mbedtls tcp_transport
                      esp_driver_i2c esp_driver_i2s esp_driver_gpio esp_driver_rmt esp_board_manager
    )
else()
    idf_component_register()
endif()

if(CONFIG_QWEN_REALTIME AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(python PYTHON)
    if(CONFIG_QWEN_REALTIME_ONLY)
        # Share the path registry without linking the full agent runtime.
        set(core_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../../../components/claw_modules/claw_core")
        target_sources(${COMPONENT_LIB} PRIVATE "${core_dir}/src/claw_paths.c")
        target_include_directories(${COMPONENT_LIB} PRIVATE "${core_dir}/include")
        # The component manifest supplies espressif/lua and its public ABI flags.
        set(skill_dir "${CMAKE_CURRENT_SOURCE_DIR}/lua/skills")
        set(skill_packer "${CMAKE_CURRENT_SOURCE_DIR}/lua/pack_skills.py")
        set(skill_header "${CMAKE_CURRENT_BINARY_DIR}/qr_skill_bundle.h")
        file(GLOB_RECURSE skill_files CONFIGURE_DEPENDS "${skill_dir}/*")
        # Removing a file must invalidate the bundle even with no newer inputs.
        set(skill_list "${CMAKE_CURRENT_BINARY_DIR}/qr_skill_inputs.txt")
        file(GENERATE OUTPUT "${skill_list}" CONTENT "${skill_files}")
        add_custom_command(OUTPUT "${skill_header}"
            COMMAND "${python}" -B "${skill_packer}" "${skill_dir}" "${skill_header}"
            DEPENDS "${skill_packer}" "${skill_list}" ${skill_files}
            VERBATIM)
        target_sources(${COMPONENT_LIB} PRIVATE "lua/qr_lua.c" "lua/qr_skills.c" "${skill_header}")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE QR_SCRIPT_SKILLS=1)
        target_include_directories(${COMPONENT_LIB} PRIVATE "lua" "${CMAKE_CURRENT_BINARY_DIR}")
    endif()
    # Keep the existing OTA layout. ESP-SR's default model partition is not used.
    idf_component_get_property(sr_dir espressif__esp-sr COMPONENT_DIR)
    set(wake_bin "${CMAKE_CURRENT_BINARY_DIR}/qr_mn7.z")
    set(pack_script "${CMAKE_CURRENT_SOURCE_DIR}/audio/pack_wake.py")
    file(GLOB wake_files CONFIGURE_DEPENDS
        "${sr_dir}/model/multinet_model/mn7_cn/*"
        "${sr_dir}/model/multinet_model/fst/*")
    add_custom_command(OUTPUT "${wake_bin}"
        COMMAND "${python}" -B "${pack_script}" "${sr_dir}" "${wake_bin}"
        DEPENDS "${pack_script}" "${sr_dir}/model/pack_model.py" "${sr_dir}/LICENSE" ${wake_files}
        VERBATIM)
    target_add_binary_data(${COMPONENT_LIB} "${wake_bin}" BINARY)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_SOURCE_DIR}/audio/qr_wake_input.pcm" BINARY ALIGN 4)

    if(QR_WAKE_PROBE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE QR_WAKE_PROBE=1)
        set(probe_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.ci/wake-probe")
        foreach(phrase wake control pause)
            target_add_binary_data(${COMPONENT_LIB} "${probe_dir}/qr_probe_${phrase}.pcm" BINARY ALIGN 4)
        endforeach()
    endif()

    # Including the file list in the command invalidates a stale package when
    # an input is removed, even if the entire optional set disappears.
    set(ack_dir "${CMAKE_CURRENT_SOURCE_DIR}/audio/ack")
    set(ack_script "${CMAKE_CURRENT_SOURCE_DIR}/audio/pack_ack.py")
    set(ack_bin "${CMAKE_CURRENT_BINARY_DIR}/qr_ack.bin")
    file(GLOB ack_files CONFIGURE_DEPENDS "${ack_dir}/*")
    add_custom_command(OUTPUT "${ack_bin}"
        COMMAND "${python}" -B "${ack_script}" "${ack_dir}" "${ack_bin}" ${ack_files}
        DEPENDS "${ack_script}" ${ack_files}
        VERBATIM)
    target_add_binary_data(${COMPONENT_LIB} "${ack_bin}" BINARY)
endif()
