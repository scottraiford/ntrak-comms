cmake_minimum_required(VERSION 3.16)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# One LVGL configuration for the device build and the host simulator. LV_CONF_PATH
# takes precedence over the LV_CONF_INCLUDE_SIMPLE the lvgl component forces.
idf_build_set_property(COMPILE_OPTIONS
    "-DLV_CONF_PATH=\"${CMAKE_CURRENT_LIST_DIR}/components/ui/lv_conf.h\"" APPEND)
project(ntrak-comms)
