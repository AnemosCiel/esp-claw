local now = device.local_time()
if not now then
    return "设备时钟尚未同步，无法提供北京时间"
end
return "北京时间 " .. now
