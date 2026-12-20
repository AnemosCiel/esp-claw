if(CONFIG_QWEN_REALTIME_ONLY)
    set(core_paths "${CMAKE_CURRENT_LIST_DIR}/../../../components/claw_modules/claw_core")
    set(app_sources realtime_main.c realtime_lua_cli.c realtime_control.c realtime_lua_commands.c
        realtime_control_platform.c s31_runtime.c
        "${core_paths}/src/claw_paths.c")
else()
    set(app_sources main.c app_fs.c edge_agent_version.c)
endif()

idf_component_register(
    SRCS ${app_sources}
    INCLUDE_DIRS "."
)

if(CONFIG_QWEN_REALTIME_ONLY)
    if(NOT CONFIG_ESP_CONSOLE_UART_DEFAULT OR NOT CONFIG_ESP_CONSOLE_SECONDARY_NONE
       OR CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG OR CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG)
        message(FATAL_ERROR "S31 requires UART0 logs and exclusive USB Serial/JTAG control")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE S31_WAVE3=1 S31_WAVE4=1)
    # Keep IDF's automatic main dependencies during early expansion. Resolve
    # the dedicated targets only after sdkconfig has selected the application.
    target_link_libraries(${COMPONENT_LIB} PRIVATE
        idf::control_plane idf::skill_registry idf::esp_driver_usb_serial_jtag)
    target_include_directories(${COMPONENT_LIB} PRIVATE
        "${core_paths}/include" "../components/qwen_realtime/lua")
endif()
