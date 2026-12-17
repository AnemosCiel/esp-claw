return "已运行 " .. tostring(device.uptime_s()) .. " 秒，内部可用内存 "
    .. tostring(device.internal_free_kib()) .. " KiB，PSRAM 可用 "
    .. tostring(device.psram_free_kib()) .. " KiB"
