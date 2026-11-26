cmake_minimum_required(VERSION 3.16)

# The Mumble server: a second firmware in this repository, for an ESP32-C6
# (Seeed XIAO ESP32-C6). Built with `make server-build`; see docs/server.md.
# Its own components are under server/components; the wire format it shares
# with the stations' client is the repository's components/mumble_wire.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../components/mumble_wire")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ntrak-server)
