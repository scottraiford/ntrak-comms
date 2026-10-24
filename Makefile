# ntrak-comms — M5Stack CoreS3 / CoreS3 SE (ESP32-S3)
#
# Flash workflow:  long-press RESET (~3 s) until the green LED lights, release,
#                  then `make flash`.
#
# ESP-IDF's export.sh does not survive between shell invocations, so every
# target sources it inline. Do not call idf.py from a bare shell.

SHELL := /bin/bash

IDF_PATH    ?= $(HOME)/esp/esp-idf
IDF_EXPORT  := $(IDF_PATH)/export.sh
PORT        ?= $(shell ls /dev/cu.usbmodem* 2>/dev/null | head -n 1)
LOG_SECONDS ?= 20
LOG_FILE    ?= /tmp/ntrak-comms.log

export IDF_CCACHE_ENABLE := 1

IDF := source "$(IDF_EXPORT)" >/dev/null &&

.DEFAULT_GOAL := help
.PHONY: help setup doctor check-idf check-port build flash erase monitor log menuconfig size clean fullclean

help:
	@echo "ntrak-comms — M5Stack CoreS3 / CoreS3 SE (ESP32-S3)"
	@echo ""
	@echo "  make doctor      check toolchain, ESP-IDF and serial port"
	@echo "  make build       compile"
	@echo "  make flash       compile + flash   (long-press RESET first)"
	@echo "  make log         flash-free: capture $(LOG_SECONDS)s of serial into $(LOG_FILE)"
	@echo "  make monitor     interactive serial monitor (Ctrl-] to exit; never returns on its own)"
	@echo "  make erase       erase the whole flash"
	@echo "  make menuconfig  edit sdkconfig (port the delta into sdkconfig.defaults)"
	@echo "  make size        binary size breakdown"
	@echo "  make clean       drop build output   |   make fullclean  also drops sdkconfig"
	@echo "  make setup       print toolchain install instructions"
	@echo ""
	@echo "  PORT=$(if $(PORT),$(PORT),<none detected>)   IDF_PATH=$(IDF_PATH)"

setup:
	@echo "brew install cmake ninja dfu-util ccache coreutils"
	@echo "git clone -b v5.5.6 --depth 1 --shallow-submodules --recursive https://github.com/espressif/esp-idf.git $(IDF_PATH)"
	@echo "$(IDF_PATH)/install.sh esp32s3"

doctor:
	@fail=0; \
	for t in cmake ninja python3 git gtimeout; do \
	  if command -v $$t >/dev/null; then echo "  ok      $$t"; \
	  else echo "  MISSING $$t"; fail=1; fi; \
	done; \
	if [ -f "$(IDF_EXPORT)" ]; then echo "  ok      esp-idf at $(IDF_PATH)"; \
	else echo "  MISSING esp-idf at $(IDF_PATH)  (make setup)"; fail=1; fi; \
	if [ -n "$(PORT)" ]; then echo "  ok      serial port $(PORT)"; \
	else echo "  none    no /dev/cu.usbmodem* (board unplugged, or not in download mode)"; fi; \
	exit $$fail

check-idf:
	@test -f "$(IDF_EXPORT)" || { \
	  echo "ESP-IDF not found at $(IDF_PATH). Run 'make setup' for install steps,"; \
	  echo "or point at an existing checkout: make build IDF_PATH=/path/to/esp-idf"; \
	  exit 1; }

check-port: check-idf
	@test -n "$(PORT)" || { \
	  echo "No serial port matching /dev/cu.usbmodem*."; \
	  echo "Long-press RESET (~3 s) until the green LED lights, release, then retry."; \
	  echo "Or name it explicitly:  make $(MAKECMDGOALS) PORT=/dev/cu.usbmodemXXXX"; \
	  exit 1; }

build: check-idf
	@$(IDF) idf.py build

flash: check-port
	@$(IDF) idf.py -p "$(PORT)" flash

erase: check-port
	@$(IDF) idf.py -p "$(PORT)" erase-flash

monitor: check-port
	@$(IDF) idf.py -p "$(PORT)" monitor

log: check-port
	@command -v gtimeout >/dev/null || { echo "gtimeout missing: brew install coreutils"; exit 1; }
	@$(IDF) gtimeout $(LOG_SECONDS) idf.py -p "$(PORT)" monitor | tee "$(LOG_FILE)" || true
	@echo "--- captured to $(LOG_FILE)"

menuconfig: check-idf
	@$(IDF) idf.py menuconfig

size: check-idf
	@$(IDF) idf.py size

clean: check-idf
	@$(IDF) idf.py fullclean

fullclean: clean
	@rm -f sdkconfig sdkconfig.old dependencies.lock
