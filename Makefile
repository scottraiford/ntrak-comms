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
	@echo "  make host-test   build and run the mumble unit tests on this Mac"
	@echo "  make host-cli    build build-host/mumble_cli (OpenSSL stands in for esp-tls)"
	@echo "  make host-itest  relay 25 voice packets through MUMBLE_SERVER=$(MUMBLE_SERVER)"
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

# ---------------------------------------------------------------- host builds
# `mumble` depends on nothing from ESP-IDF, so its unit tests and a CLI build
# and run on the Mac with plain cc. OpenSSL stands in for esp-tls behind the
# same injected transport interface.

HOST_BUILD     := build-host
HOST_CC        ?= cc
OPENSSL_DIR    ?= $(shell brew --prefix openssl@3 2>/dev/null)
HOST_CFLAGS    := -std=gnu17 -g -O1 -Wall -Wextra -Wno-unused-parameter \
                  -Icomponents/mumble -Icomponents/mumble/include -Icomponents/mumble/host
MUMBLE_SRCS    := $(wildcard components/mumble/*.c)
MUMBLE_TESTS   := $(patsubst components/mumble/host/test_%.c,$(HOST_BUILD)/test_%,$(wildcard components/mumble/host/test_*.c))
MUMBLE_SERVER  ?= 192.168.26.1
MUMBLE_CHANNEL ?= Red team

.PHONY: host-test host-cli host-itest

host-test: $(MUMBLE_TESTS)
	@for t in $^; do printf '%-26s ' "$$t"; $$t || exit 1; done

$(HOST_BUILD)/test_%: components/mumble/host/test_%.c $(MUMBLE_SRCS) components/mumble/host/check.h | $(HOST_BUILD)
	@$(HOST_CC) $(HOST_CFLAGS) -o $@ $(filter %.c,$^)

$(HOST_BUILD)/mumble_cli: components/mumble/host/mumble_cli.c components/mumble/host/transport_openssl.c $(MUMBLE_SRCS) | $(HOST_BUILD)
	@test -n "$(OPENSSL_DIR)" || { echo "openssl@3 not found: brew install openssl@3"; exit 1; }
	@$(HOST_CC) $(HOST_CFLAGS) -I$(OPENSSL_DIR)/include -o $@ $^ -L$(OPENSSL_DIR)/lib -lssl -lcrypto

host-cli: $(HOST_BUILD)/mumble_cli

# Two clients in one channel on a real server: one sends 25 fake voice packets,
# the other counts what the server relays. No codec involved.
host-itest: $(HOST_BUILD)/mumble_cli
	@$(HOST_BUILD)/mumble_cli $(MUMBLE_SERVER) -u ntrak-listen -j "$(MUMBLE_CHANNEL)" -l 6 > $(HOST_BUILD)/itest-listen.log 2>&1 & \
	 pid=$$!; sleep 2; \
	 $(HOST_BUILD)/mumble_cli $(MUMBLE_SERVER) -u ntrak-send -j "$(MUMBLE_CHANNEL)" -s 25 > $(HOST_BUILD)/itest-send.log 2>&1 \
	   || { echo "sender failed:"; cat $(HOST_BUILD)/itest-send.log; kill $$pid 2>/dev/null; exit 1; }; \
	 wait $$pid; \
	 if grep -q "voice packets received: 25 " $(HOST_BUILD)/itest-listen.log; then \
	   echo "host-itest: 25/25 voice packets relayed through $(MUMBLE_SERVER) (\"$(MUMBLE_CHANNEL)\")"; \
	 else echo "host-itest FAILED:"; cat $(HOST_BUILD)/itest-listen.log; exit 1; fi

$(HOST_BUILD):
	@mkdir -p $@
