cmake_minimum_required(VERSION 3.16)
# The shared Wi-Fi driver uses the same NVS initializer on both chips.
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../firmware/components/kbx_nvs")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(kombify_box_c6)
