# The bench is a separate application. It is never linked into edge_agent.
cmake_minimum_required(VERSION 3.22)
get_filename_component(EDGE_APP "${CMAKE_CURRENT_LIST_DIR}/../../application/edge_agent" ABSOLUTE)
set(EXTRA_COMPONENT_DIRS
    "${EDGE_APP}/managed_components/espressif__lua"
    "${EDGE_APP}/managed_components/espressif__esp_codec_dev")
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(s31_wave1)
