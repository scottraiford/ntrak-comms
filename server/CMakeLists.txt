cmake_minimum_required(VERSION 3.16)

# The Mumble server: a second firmware in this repository, for a Seeed XIAO
# ESP32-C6 (`make server-build`) or a Waveshare ESP32-P4-ETH (`make
# server-p4-build`); the target picks the board (main/board.h, docs/server.md).
# Its own components are under server/components; the wire format it shares
# with the stations' client is the repository's components/mumble_wire.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components/mumble_wire")
# The P4-ETH's speaker decodes with the stations' libopus (main/speaker.c); the
# XIAO has no speaker and does not build it. The Makefile passes IDF_TARGET.
if(IDF_TARGET STREQUAL "esp32p4")
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components/opus")
endif()
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# The boards' managed components differ (only the P4 has the Tailscale client):
# a lock file each, so building one does not re-solve the other's.
idf_build_set_property(DEPENDENCIES_LOCK "dependencies.lock.${IDF_TARGET}")
project(ntrak-server)
