# SPDX-License-Identifier: Apache-2.0
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_QWEN_REALTIME_ONLY)
    idf_component_register(
        SRC_DIRS "." "txn" "kv" "mount"
        INCLUDE_DIRS "include"
        PRIV_INCLUDE_DIRS "." "../../../../components/claw_modules/claw_core/include"
        PRIV_REQUIRES esp_partition esp_blockdev wear_levelling fatfs esp_rom spi_flash esp_timer)
else()
    idf_component_register()
endif()

if(CONFIG_QWEN_REALTIME_ONLY AND NOT CMAKE_BUILD_EARLY_EXPANSION)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE S31_WAVE4=1)
endif()
