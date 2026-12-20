# Do not link the native USB driver into the generic application.
if(CMAKE_BUILD_EARLY_EXPANSION OR CONFIG_QWEN_REALTIME_ONLY)
    idf_component_register(
        SRCS "wire/ctrl_wire.c" "usb/ctrl_link.c" "usb/ctrl_usb.c" "diag/ctrl_diag.c"
        INCLUDE_DIRS "include"
        PRIV_INCLUDE_DIRS "wire" "diag"
        PRIV_REQUIRES esp_driver_usb_serial_jtag esp_timer
    )
else()
    idf_component_register()
endif()
