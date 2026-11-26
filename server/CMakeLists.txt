cmake_minimum_required(VERSION 3.16)

# The Mumble server: a second firmware in this repository, for an ESP32-C6
# (Seeed XIAO ESP32-C6). Built with `make server-build`; see docs/server.md.
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ntrak-server)
