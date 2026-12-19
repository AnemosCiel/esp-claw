get_filename_component(edge "${CMAKE_CURRENT_LIST_DIR}/../../../application/edge_agent" ABSOLUTE)
set(audio "${edge}/components/qwen_realtime/audio")
idf_component_register(
    SRCS "w1_main.c" "w1_audio.c" "w1_bdl.c" "w1_lua.c"
         "${audio}/qr_audio_board.c" "${audio}/qr_audio_dsp.c"
    PRIV_INCLUDE_DIRS "." "${audio}" "${edge}/boards/espressif/esp32_s31_coreboard1"
    PRIV_REQUIRES app_update esp_app_format esp_blockdev esp_partition esp_driver_usb_serial_jtag
                  esp_driver_gpio esp_driver_i2c esp_driver_i2s esp_timer esp_rom esp_psram
                  spi_flash esp_hal_mspi esp_mm esp_system wear_levelling fatfs espressif__lua
                  espressif__esp_codec_dev)
target_link_options(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=i2s_channel_enable"
    "-Wl,--wrap=esp_partition_erase_range"
    "-Wl,--wrap=esp_partition_write")
