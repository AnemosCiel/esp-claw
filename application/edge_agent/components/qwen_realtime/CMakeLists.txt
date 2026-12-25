# IDF resolves component dependencies before sdkconfig is available.
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_QWEN_REALTIME)
    # SRC_DIRS also discovers the dedicated sources. Keep them out of the
    # generic archive entirely, including new indicator translation units.
    set(qr_excluded)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT CONFIG_QWEN_REALTIME_ONLY)
        file(GLOB qr_excluded CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/qr_indicator*.c")
        list(APPEND qr_excluded config/qr_memory.c config/qr_volume.c net/qr_tool_action.c net/qr_probe.c)
    endif()
    idf_component_register(
        SRC_DIRS "." "audio" "net" "config"
        EXCLUDE_SRCS ${qr_excluded}
        INCLUDE_DIRS "include" "config"
        PRIV_INCLUDE_DIRS "." "audio" "net" "../../boards/espressif/esp32_s31_coreboard1"
        PRIV_REQUIRES nvs_flash esp_timer esp_event esp_netif esp_wifi mbedtls tcp_transport
                      esp_driver_i2c esp_driver_i2s esp_driver_gpio esp_driver_rmt esp_board_manager
                      board_profile engine data_store s31_json
    )
else()
    idf_component_register()
endif()

if(CONFIG_QWEN_REALTIME AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    idf_build_get_property(python PYTHON)
    if(CONFIG_QWEN_REALTIME_ONLY)
        # The component manifest supplies espressif/lua and its public ABI flags.
        set(skill_dir "${CMAKE_CURRENT_SOURCE_DIR}/lua/skills")
        set(skill_packer "${CMAKE_CURRENT_SOURCE_DIR}/lua/pack_skills.py")
        set(skill_header "${CMAKE_CURRENT_BINARY_DIR}/qr_skill_bundle.h")
        set(default_header "${CMAKE_CURRENT_BINARY_DIR}/qr_lua_defaults.h")
        set(default_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../fatfs_image/storage/scripts")
        file(GLOB_RECURSE skill_files CONFIGURE_DEPENDS "${skill_dir}/*")
        file(GLOB default_files CONFIGURE_DEPENDS
             "${default_dir}/espclaw_*.lua" "${default_dir}/lib/espclaw_*/init.lua")
        # Removing a file must invalidate the bundle even with no newer inputs.
        set(skill_list "${CMAKE_CURRENT_BINARY_DIR}/qr_skill_inputs.txt")
        file(GENERATE OUTPUT "${skill_list}" CONTENT "${skill_files};${default_files}")
        add_custom_command(OUTPUT "${skill_header}" "${default_header}"
            COMMAND "${python}" -B "${skill_packer}" --wave4 "${skill_dir}" "${skill_header}"
            DEPENDS "${skill_packer}" "${skill_list}" ${skill_files} ${default_files}
            VERBATIM)
        target_sources(${COMPONENT_LIB} PRIVATE "lua/qr_lua.c" "lua/qr_skills.c" "lua/qr_script_store.c"
                       "lua/qr_weather.c" "${skill_header}" "${default_header}")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE QR_SCRIPT_SKILLS=1 S31_WAVE3=1 S31_WAVE4=1)
        target_link_libraries(${COMPONENT_LIB} PRIVATE idf::skill_registry idf::esp_http_client)
        target_include_directories(${COMPONENT_LIB} PRIVATE "lua" "${CMAKE_CURRENT_BINARY_DIR}")
    endif()
    # Keep the existing OTA layout. ESP-SR's default model partition is not used.
    idf_component_get_property(sr_dir espressif__esp-sr COMPONENT_DIR)
    set(wake_bin "${CMAKE_CURRENT_BINARY_DIR}/qr_mn7.z")
    set(pack_script "${CMAKE_CURRENT_SOURCE_DIR}/audio/pack_wake.py")
    file(GLOB wake_files CONFIGURE_DEPENDS
        "${sr_dir}/model/multinet_model/mn7_cn/*"
        "${sr_dir}/model/multinet_model/fst/*")
    set(wake_args)
    set(wake_pcm qr_wake_input.pcm)
    if(CONFIG_QWEN_REALTIME_ONLY)
        set(wake_args --s31)
        set(wake_pcm qr_wake_s31.pcm)
        # The SDK builds ESP-DL's C++ graph runtime at -O3. Prefer size for
        # this one dependency of WakeNet 10, leaving target kernels intact.
        idf_component_get_property(wake_dl espressif__esp-dl COMPONENT_LIB)
        target_compile_options(${wake_dl} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:-Oz>")
        # ESP-SR packages 15 kernels together. Retain the SDK instructions,
        # but let --gc-sections discard the unused variants in this build.
        set(sr_split "${CMAKE_CURRENT_SOURCE_DIR}/audio/split_sr_kernels.py")
        set(sr_archive "${sr_dir}/lib/esp32s31/libdl_lib.a")
        set(sr_asm "${CMAKE_CURRENT_BINARY_DIR}/qr_sr_kernels.S")
        add_custom_command(OUTPUT "${sr_asm}"
            COMMAND "${python}" -B "${sr_split}" "${CMAKE_AR}" "${CMAKE_LINKER}" "${sr_archive}" "${sr_asm}"
            BYPRODUCTS "${CMAKE_CURRENT_BINARY_DIR}/qr_sr_kernels.elf"
                       "${CMAKE_CURRENT_BINARY_DIR}/dl_esp32p4_sr_s8_unaligned_conv2d.S.obj"
            DEPENDS "${sr_split}" "${sr_archive}" VERBATIM)
        target_sources(${COMPONENT_LIB} PRIVATE "${sr_asm}")
        # Pin all four entry points referenced by the SDK's neural operators,
        # including variants whose callers may be dead in this model pair.
        foreach(entry cfg_round s8_unaligned_conv2d_11cn s8_unaligned_conv2d_33cn s8_unaligned_conv2d_hwcn)
            target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:-u,dl_esp32p4_sr_${entry}")
        endforeach()
        file(GLOB sophia_files CONFIGURE_DEPENDS "${sr_dir}/model/wakenet_model/wn10_sophia/*")
        list(APPEND wake_files ${sophia_files})
    endif()
    add_custom_command(OUTPUT "${wake_bin}"
        COMMAND "${python}" -B "${pack_script}" "${sr_dir}" "${wake_bin}" ${wake_args}
        DEPENDS "${pack_script}" "${sr_dir}/model/pack_model.py" "${sr_dir}/LICENSE" ${wake_files}
        VERBATIM)
    target_add_binary_data(${COMPONENT_LIB} "${wake_bin}" BINARY)
    target_add_binary_data(${COMPONENT_LIB} "${CMAKE_CURRENT_SOURCE_DIR}/audio/${wake_pcm}" BINARY ALIGN 4)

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
