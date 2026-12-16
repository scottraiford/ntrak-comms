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
.PHONY: help setup doctor check-idf check-port build flash erase monitor log menuconfig size clean fullclean provision flash-config ota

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
	@echo "  make provision STATION=n   build-host/nvs-n.bin from stations.csv (CSV=... to override)"
	@echo "  make flash-config STATION=n  rebuild that image from the CSV and write it to the nvs partition"
	@echo ""
	@echo "  make ota HOST=ip push build/ntrak-comms.bin to a station in remote-configuration mode"
	@echo ""
	@echo "  make host-test   build and run the mumble unit tests on this Mac"
	@echo "  make host-cli    build build-host/mumble_cli (OpenSSL stands in for esp-tls)"
	@echo "  make host-itest  relay 25 voice packets through MUMBLE_SERVER=$(MUMBLE_SERVER)"
	@echo "  make host-voice  a talker and a listener station, real codec, through MUMBLE_SERVER"
	@echo "  make ui-sim      run the UI in an SDL window (c: two-finger swipe, d: drop server, x: deny join)"
	@echo "  make ui-shots    headless tour of every screen -> build-host/shots/*.png"
	@echo "  make mac-app     the whole station as a macOS app (build-host/NTrak Comms.app); make mac-run opens it;"
	@echo "                   its remote configuration page is http://localhost:8080/"
	@echo "  make logo        regenerate the splash and web-page logo assets from assets/"
	@echo ""
	@echo "  The server (docs/server.md): server-* for the XIAO ESP32-C6, server-p4-* for the P4-ETH"
	@echo "  make server-build / server-p4-build      compile"
	@echo "  make server-flash / server-p4-flash      compile + flash over USB"
	@echo "  make server-flash-config / server-p4-flash-config  server.csv into the nvs partition"
	@echo "  make server-log / server-p4-log          capture serial (the P4's resets the board)"
	@echo "  make server-ota HOST=ip / server-p4-ota  push a build; upload opens for 10 min after a"
	@echo "                   power-on or RESET (or, on the XIAO, a 3 s button hold)"
	@echo "  make server-test   the server core's tests   |   make server-run  the core on this Mac"
	@echo "  make server-load HOST=ip        how many clients, and the memory each costs"
	@echo "  make server-voice-load HOST=ip  how many can talk at once (TALKERS= LISTENERS= SECONDS= CHANNEL=)"
	@echo ""
	@echo "  PORT=$(if $(PORT),$(PORT),<none detected>)   IDF_PATH=$(IDF_PATH)"

setup:
	@echo "brew install cmake ninja dfu-util ccache coreutils"
	@echo "git clone -b v5.5.6 --depth 1 --shallow-submodules --recursive https://github.com/espressif/esp-idf.git $(IDF_PATH)"
	@echo "$(IDF_PATH)/install.sh esp32s3"
	@echo "git submodule update --init          # libopus, under components/opus"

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

# ---- per-station configuration (docs/ui.md §6, tools/provision.py) ----
STATION ?=
CSV     ?= stations.csv

provision: check-idf
	@test -n "$(STATION)" || { echo "usage: make provision STATION=<id> [CSV=stations.csv]"; exit 1; }
	@test -f "$(CSV)" || { echo "$(CSV) not found - copy stations.example.csv to stations.csv and fill it in"; exit 1; }
	@$(IDF) python tools/provision.py "$(STATION)" --csv "$(CSV)"

# Writes only the nvs partition (offset and size from partitions.csv); the firmware is untouched.
# The image is rebuilt from $(CSV) first, every time: an image left over from before an edit
# to the CSV would otherwise be flashed silently.
flash-config: check-port
	@test -n "$(STATION)" || { echo "usage: make flash-config STATION=<id> [CSV=stations.csv]"; exit 1; }
	@$(MAKE) --no-print-directory provision STATION="$(STATION)" CSV="$(CSV)"
	@$(IDF) python -m esptool --chip esp32s3 -p "$(PORT)" write_flash 0x9000 "$(HOST_BUILD)/nvs-$(STATION).bin"

# ---- OTA (docs/architecture.md, "OTA") ----
# Pushes the image to a station's page. The station must be in remote-
# configuration mode (Configuration > Enable remote configuration); it restarts into the new image.
ota: check-idf
	@test -n "$(HOST)" || { echo "usage: make ota HOST=<station ip>   (the station shows it in remote-configuration mode)"; exit 1; }
	@test -f build/ntrak-comms.bin || { echo "run: make build"; exit 1; }
	@curl -sS --fail-with-body -H "Content-Type: application/octet-stream" --data-binary @build/ntrak-comms.bin "http://$(HOST)/ota"; echo

fullclean: clean
	@rm -f sdkconfig sdkconfig.old dependencies.lock

# ---------------------------------------------------------------- the server
# The Mumble server, a second firmware (server/, docs/server.md), for two boards:
# a Seeed XIAO ESP32-C6 (server-*) and a Waveshare ESP32-P4-ETH (server-p4-*),
# one source tree, a build directory and a generated sdkconfig each. Same rules
# as the stations: flash, flash-config, log, monitor and ota are hardware access.
# esptool checks the chip, so these refuse the wrong board (or a station's S3)
# even when it is the first /dev/cu.usbmodem*.

SERVER_DIR := server
SERVER_IDF := $(IDF) idf.py -C $(SERVER_DIR) -B $(SERVER_DIR)/build -D IDF_TARGET=esp32c6
SERVER_P4  := -C $(SERVER_DIR) -B $(SERVER_DIR)/build-p4 -D IDF_TARGET=esp32p4 -D SDKCONFIG=$(CURDIR)/$(SERVER_DIR)/sdkconfig.p4
SERVER_P4_IDF := $(IDF) idf.py $(SERVER_P4)
SERVER_CSV ?= server.csv
N          ?= 40
HOLD       ?= 30

.PHONY: server-build server-flash server-log server-monitor server-size \
        server-clean server-provision server-flash-config server-load server-voice-load server-test server-ota \
        server-p4-build server-p4-flash server-p4-log server-p4-monitor server-p4-size \
        server-p4-clean server-p4-flash-config server-p4-ota

# The variables are defined with the host builds below, so expand them at run time.
server-test:
	@$(MAKE) --no-print-directory $(SERVER_TESTS)
	@for t in $(SERVER_TESTS); do printf '%-26s ' "$$t"; $$t || exit 1; done

server-build: check-idf
	@$(SERVER_IDF) build

server-flash: check-port
	@$(SERVER_IDF) -p "$(PORT)" flash

# Attaches without resetting: opening a log must not drop the server's clients (and on
# this C6 a reset over USB can leave it in the ROM's download mode). The firmware prints
# a status line every 10 s until WiFi is up, then every minute.
server-log: check-port
	@command -v gtimeout >/dev/null || { echo "gtimeout missing: brew install coreutils"; exit 1; }
	@$(IDF) gtimeout $(LOG_SECONDS) idf.py -C $(SERVER_DIR) -B $(SERVER_DIR)/build -p "$(PORT)" monitor --no-reset | tee "$(LOG_FILE)" || true
	@echo "--- captured to $(LOG_FILE)"

server-monitor: check-port
	@$(SERVER_IDF) -p "$(PORT)" monitor

server-size: check-idf
	@$(SERVER_IDF) size

server-clean: check-idf
	@$(SERVER_IDF) fullclean; rm -f $(SERVER_DIR)/sdkconfig $(SERVER_DIR)/sdkconfig.old

server-provision: check-idf
	@test -f "$(SERVER_CSV)" || { echo "$(SERVER_CSV) not found - copy server.example.csv to server.csv and fill it in"; exit 1; }
	@$(IDF) python tools/server_provision.py --csv "$(SERVER_CSV)" $(if $(PROVISION_BOARD),--board $(PROVISION_BOARD) --out "$(HOST_BUILD)/server-nvs-$(PROVISION_BOARD).bin")

# Pushes the image to the server's page; the server restarts into it. Upload is open
# only for ten minutes after a power-on or RESET, or after holding the button 3 s.
server-ota: check-idf
	@test -n "$(HOST)" || { echo "usage: make server-ota HOST=<server ip>"; exit 1; }
	@test -f $(SERVER_DIR)/build/ntrak-server.bin || { echo "run: make server-build"; exit 1; }
	@curl -sS --fail-with-body -H "Content-Type: application/octet-stream" --data-binary @$(SERVER_DIR)/build/ntrak-server.bin "http://$(HOST)/ota"; echo

# Writes only the nvs partition (server/partitions.csv); rebuilt from the CSV every time.
server-flash-config: check-port
	@$(MAKE) --no-print-directory server-provision SERVER_CSV="$(SERVER_CSV)"
	@$(IDF) python -m esptool --chip esp32c6 -p "$(PORT)" write_flash 0x9000 "$(HOST_BUILD)/server-nvs.bin"

# The Waveshare ESP32-P4-ETH: Ethernet and Tailscale, no WiFi, button or light.
# Its console is a CH343P on UART0, which resets the board when the port opens, so
# server-p4-log shows the boot (and drops the server's clients: say so first).
# Firmware upload opens for ten minutes after a power-on or RESET (opening the port
# counts), never after a restart from the page.
server-p4-build: check-idf
	@$(SERVER_P4_IDF) build

server-p4-flash: check-port
	@$(SERVER_P4_IDF) -p "$(PORT)" flash

server-p4-log: check-port
	@command -v gtimeout >/dev/null || { echo "gtimeout missing: brew install coreutils"; exit 1; }
	@$(IDF) gtimeout $(LOG_SECONDS) idf.py $(SERVER_P4) -p "$(PORT)" monitor | tee "$(LOG_FILE)" || true
	@echo "--- captured to $(LOG_FILE)"

server-p4-monitor: check-port
	@$(SERVER_P4_IDF) -p "$(PORT)" monitor

server-p4-size: check-idf
	@$(SERVER_P4_IDF) size

server-p4-clean: check-idf
	@$(SERVER_P4_IDF) fullclean; rm -f $(SERVER_DIR)/sdkconfig.p4 $(SERVER_DIR)/sdkconfig.p4.old

server-p4-ota: check-idf
	@test -n "$(HOST)" || { echo "usage: make server-p4-ota HOST=<server ip or tailnet address>"; exit 1; }
	@test -f $(SERVER_DIR)/build-p4/ntrak-server.bin || { echo "run: make server-p4-build"; exit 1; }
	@curl -sS --fail-with-body -H "Content-Type: application/octet-stream" --data-binary @$(SERVER_DIR)/build-p4/ntrak-server.bin "http://$(HOST)/ota"; echo

server-p4-flash-config: check-port
	@$(MAKE) --no-print-directory server-provision SERVER_CSV="$(SERVER_CSV)" PROVISION_BOARD=p4
	@$(IDF) python -m esptool --chip esp32p4 -p "$(PORT)" write_flash 0x9000 "$(HOST_BUILD)/server-nvs-p4.bin"

# Milestone 0: TLS clients one at a time against a running server, heap read after each.
server-load: check-idf
	@test -n "$(HOST)" || { echo "usage: make server-load HOST=<server ip> [N=40] [HOLD=30]"; exit 1; }
	@$(IDF) python tools/server_load.py "$(HOST)" -n $(N) --hold $(HOLD)

# ---------------------------------------------------------------- host builds
# `mumble` and the UI screens include no ESP-IDF header, so their unit tests
# and tools build and run on the Mac with plain cc. OpenSSL stands in for
# esp-tls; SDL stands in for the panel.

HOST_BUILD     := build-host
HOST_CC        ?= cc
OPENSSL_DIR    ?= $(shell brew --prefix openssl@3 2>/dev/null)
HOST_CFLAGS    := -std=gnu17 -g -O1 -Wall -Wextra -Wno-unused-parameter \
                  -Icomponents/contracts/include -Icomponents/contracts/host
MUMBLE_CFLAGS  := -Icomponents/mumble -Icomponents/mumble/include -Icomponents/mumble/host -Icomponents/mumble_wire/include
WIRE_SRCS      := $(wildcard components/mumble_wire/*.c)
MUMBLE_SRCS    := $(wildcard components/mumble/*.c) $(WIRE_SRCS)
WIRE_TESTS     := $(patsubst components/mumble_wire/host/test_%.c,$(HOST_BUILD)/test_%,$(wildcard components/mumble_wire/host/test_*.c))
MUMBLE_TESTS   := $(patsubst components/mumble/host/test_%.c,$(HOST_BUILD)/test_%,$(wildcard components/mumble/host/test_*.c))
UI_TESTS       := $(HOST_BUILD)/test_gesture
STATION_TESTS  := $(HOST_BUILD)/test_station
AUDIO_TESTS    := $(HOST_BUILD)/test_pipeline $(HOST_BUILD)/test_aec $(HOST_BUILD)/test_gate
SERVER_CORE    := server/components/server_core
SERVER_CFLAGS  := -I$(SERVER_CORE)/include -I$(SERVER_CORE)
SERVER_SRCS    := $(wildcard $(SERVER_CORE)/*.c)
SERVER_TESTS   := $(HOST_BUILD)/test_server $(HOST_BUILD)/test_config $(HOST_BUILD)/test_syslog $(HOST_BUILD)/test_logring

# The vendored libopus, built on the host with the device's configuration.
OPUS_SRC_DIR   := components/opus/opus
OPUS_SRCS      := $(filter-out %_demo.c %/opus_compare.c %/qext_compare.c %/mini_kfft.c %/analysis.c %/mlp.c %/mlp_data.c, \
                  $(wildcard $(OPUS_SRC_DIR)/celt/*.c $(OPUS_SRC_DIR)/silk/*.c $(OPUS_SRC_DIR)/silk/fixed/*.c $(OPUS_SRC_DIR)/src/*.c))
OPUS_OBJS      := $(patsubst $(OPUS_SRC_DIR)/%.c,$(HOST_BUILD)/opus/%.o,$(OPUS_SRCS))
OPUS_CFLAGS    := -I$(OPUS_SRC_DIR)/include -I$(OPUS_SRC_DIR) -I$(OPUS_SRC_DIR)/celt -I$(OPUS_SRC_DIR)/silk \
                  -I$(OPUS_SRC_DIR)/silk/fixed -I$(OPUS_SRC_DIR)/src \
                  -DOPUS_BUILD -DFIXED_POINT=1 -DDISABLE_FLOAT_API -DVAR_ARRAYS -DHAVE_LRINT -DHAVE_LRINTF -DPACKAGE_VERSION=\"1.6.1\"
MUMBLE_SERVER  ?= 192.168.8.1
MUMBLE_CHANNEL ?= Red

LVGL_DIR       := managed_components/lvgl__lvgl
LVGL_SRCS      := $(shell find $(LVGL_DIR)/src -name '*.c' 2>/dev/null)
LVGL_OBJS      := $(patsubst $(LVGL_DIR)/src/%.c,$(HOST_BUILD)/lvgl/%.o,$(LVGL_SRCS))
LVGL_CFLAGS    := -I$(LVGL_DIR)/include -I$(LVGL_DIR) -I$(LVGL_DIR)/src \
                  -DLV_CONF_PATH='"$(CURDIR)/components/ui/lv_conf.h"' $(shell sdl2-config --cflags 2>/dev/null)
UI_SRCS        := components/ui/ui.c components/ui/ui_theme.c components/ui/ui_splash.c \
                  components/ui/ui_ptt.c components/ui/ui_config.c components/ui/gesture.c \
                  components/contracts/station_config.c components/contracts/station_schema.c
UI_CFLAGS      := -Icomponents/ui -Icomponents/ui/include

.PHONY: host-test host-cli host-itest host-voice ui-sim ui-shots logo mac mac-app mac-run

host-test: $(WIRE_TESTS) $(MUMBLE_TESTS) $(UI_TESTS) $(STATION_TESTS) $(AUDIO_TESTS) $(SERVER_TESTS)
	@for t in $^; do printf '%-26s ' "$$t"; $$t || exit 1; done

# The server core against the stations' own client, in one process (server/).
$(HOST_BUILD)/test_server: $(SERVER_CORE)/host/test_server.c $(SERVER_SRCS) $(MUMBLE_SRCS) | $(HOST_BUILD)
	@$(HOST_CC) $(HOST_CFLAGS) $(MUMBLE_CFLAGS) $(SERVER_CFLAGS) -o $@ $(filter %.c,$^)

$(HOST_BUILD)/test_syslog: $(SERVER_CORE)/host/test_syslog.c $(SERVER_CORE)/srv_syslog.c | $(HOST_BUILD)
	@$(HOST_CC) $(HOST_CFLAGS) $(SERVER_CFLAGS) -o $@ $(filter %.c,$^)

$(HOST_BUILD)/test_logring: $(SERVER_CORE)/host/test_logring.c $(SERVER_CORE)/srv_logring.c | $(HOST_BUILD)
	@$(HOST_CC) $(HOST_CFLAGS) $(SERVER_CFLAGS) -o $@ $(filter %.c,$^)

$(HOST_BUILD)/test_config: server/components/server_config/host/test_config.c server/components/server_config/server_config.c $(SERVER_SRCS) $(WIRE_SRCS) | $(HOST_BUILD)
	@$(HOST_CC) $(HOST_CFLAGS) $(SERVER_CFLAGS) -Iserver/components/server_config/include -Icomponents/mumble_wire/include -o $@ $(filter %.c,$^)

# The server on this Mac: the core behind OpenSSL with the device's TLS settings.
$(HOST_BUILD)/ntrak_server: server/host/server_mac.c $(SERVER_SRCS) $(WIRE_SRCS) | $(HOST_BUILD)
	@test -n "$(OPENSSL_DIR)" || { echo "openssl@3 not found: brew install openssl@3"; exit 1; }
	@$(HOST_CC) $(HOST_CFLAGS) $(SERVER_CFLAGS) -Icomponents/mumble_wire/include -I$(OPENSSL_DIR)/include \
	   -o $@ $(filter %.c,$^) -L$(OPENSSL_DIR)/lib -lssl -lcrypto

.PHONY: server-run server-itest
# Foreground until Ctrl-C. SERVER_ARGS: --port N, --max-users N, -v.
server-run: $(HOST_BUILD)/ntrak_server
	@$(HOST_BUILD)/ntrak_server $(SERVER_ARGS)

# The stations' host clients through a server on this Mac: 25 packets relayed
# over UDP (host-itest), then a talking and a listening station (host-voice).
# Nothing reaches a shared server.
server-itest: $(HOST_BUILD)/ntrak_server $(HOST_BUILD)/mumble_cli $(HOST_BUILD)/station_cli
	@$(HOST_BUILD)/ntrak_server > $(HOST_BUILD)/server-itest.log 2>&1 & pid=$$!; sleep 1; \
	 $(MAKE) --no-print-directory host-itest MUMBLE_SERVER=127.0.0.1 MUMBLE_CHANNEL=Red && \
	 $(MAKE) --no-print-directory host-voice MUMBLE_SERVER=127.0.0.1; rc=$$?; \
	 kill $$pid; wait $$pid 2>/dev/null; \
	 if [ $$rc -ne 0 ]; then echo "--- server log:"; cat $(HOST_BUILD)/server-itest.log; fi; exit $$rc

$(HOST_BUILD)/test_%: components/mumble_wire/host/test_%.c $(WIRE_SRCS) | $(HOST_BUILD)
	@$(HOST_CC) $(HOST_CFLAGS) -Icomponents/mumble_wire/include -o $@ $(filter %.c,$^)

$(HOST_BUILD)/test_%: components/mumble/host/test_%.c $(MUMBLE_SRCS) | $(HOST_BUILD)
	@$(HOST_CC) $(HOST_CFLAGS) $(MUMBLE_CFLAGS) -o $@ $(filter %.c,$^)

$(HOST_BUILD)/test_gesture: components/ui/host/test_gesture.c components/ui/gesture.c | $(HOST_BUILD)
	@$(HOST_CC) $(HOST_CFLAGS) $(UI_CFLAGS) -o $@ $(filter %.c,$^)

$(HOST_BUILD)/test_station: components/station/host/test_station.c components/station/station_core.c components/station/station_syslog.c components/contracts/station_config.c components/contracts/station_schema.c | $(HOST_BUILD)
	@$(HOST_CC) $(HOST_CFLAGS) -Icomponents/station/include -Icomponents/station -o $@ $(filter %.c,$^)

$(HOST_BUILD)/opus/%.o: $(OPUS_SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	@$(HOST_CC) -std=gnu17 -O2 -w $(OPUS_CFLAGS) -c -o $@ $<

$(HOST_BUILD)/test_pipeline: components/audio/host/test_pipeline.c components/audio/audio_pipeline.c components/audio/audio_aec.c components/audio/audio_gate.c components/audio/codec_libopus.c $(OPUS_OBJS) | $(HOST_BUILD)
	@test -n "$(OPUS_SRCS)" || { echo "libopus submodule missing: git submodule update --init"; exit 1; }
	@$(HOST_CC) $(HOST_CFLAGS) -Icomponents/audio -I$(OPUS_SRC_DIR)/include -o $@ $(filter %.c,$^) $(OPUS_OBJS) -lm

$(HOST_BUILD)/test_aec: components/audio/host/test_aec.c components/audio/audio_aec.c | $(HOST_BUILD)
	@$(HOST_CC) $(HOST_CFLAGS) -O2 -Icomponents/audio -o $@ $(filter %.c,$^) -lm

$(HOST_BUILD)/test_gate: components/audio/host/test_gate.c components/audio/audio_gate.c | $(HOST_BUILD)
	@$(HOST_CC) $(HOST_CFLAGS) -Icomponents/audio -o $@ $(filter %.c,$^) -lm

$(HOST_BUILD)/mumble_cli: components/mumble/host/mumble_cli.c components/mumble/host/transport_openssl.c components/mumble/host/udp_posix.c $(MUMBLE_SRCS) | $(HOST_BUILD)
	@test -n "$(OPENSSL_DIR)" || { echo "openssl@3 not found: brew install openssl@3"; exit 1; }
	@$(HOST_CC) $(HOST_CFLAGS) $(MUMBLE_CFLAGS) -I$(OPENSSL_DIR)/include -o $@ $^ -L$(OPENSSL_DIR)/lib -lssl -lcrypto

host-cli: $(HOST_BUILD)/mumble_cli

$(HOST_BUILD)/voice_load: server/host/voice_load.c components/mumble/host/transport_openssl.c components/mumble/host/udp_posix.c $(MUMBLE_SRCS) $(OPUS_OBJS) | $(HOST_BUILD)
	@test -n "$(OPENSSL_DIR)" || { echo "openssl@3 not found: brew install openssl@3"; exit 1; }
	@$(HOST_CC) $(HOST_CFLAGS) -O2 $(MUMBLE_CFLAGS) -I$(OPUS_SRC_DIR)/include -I$(OPENSSL_DIR)/include -o $@ $(filter %.c,$^) $(OPUS_OBJS) \
	   -L$(OPENSSL_DIR)/lib -lssl -lcrypto -lm

# Voice under load: TALKERS of the stations' own clients talk at once (1, 2, 3, 4,
# 6 ... up to TALKERS, SECONDS each) into CHANNEL (an id; 0 is the root, which
# Lobby does not hear), LISTENERS more only listen, and every stream's loss,
# lateness and trip time through the server is measured. Each talker sends real
# Opus at a station's settings, a chime of its own note once a second, so anyone
# in that channel hears them. Connects to a live server.
server-voice-load: $(HOST_BUILD)/voice_load
	@test -n "$(HOST)" || { echo "usage: make server-voice-load HOST=<server ip> [TALKERS=12] [LISTENERS=2] [SECONDS=10] [CHANNEL=0] [VOICE_ARGS=...]"; exit 1; }
	@$(HOST_BUILD)/voice_load "$(HOST)" -n $(or $(TALKERS),12) -L $(or $(LISTENERS),2) -t $(or $(SECONDS),10) -c $(or $(CHANNEL),0) $(VOICE_ARGS)

# The whole station minus hardware: core + bridge + real Mumble client (TLS, UDP)
# + audio pipeline with the vendored libopus, as talker and listener.
STATION_CLI_SRCS := components/station/host/station_cli.c components/station/station_core.c components/contracts/station_config.c \
                    components/station/station_bridge.c components/station/station_discover.c components/audio/audio_pipeline.c components/audio/audio_aec.c components/audio/audio_gate.c \
                    components/audio/codec_libopus.c components/mumble/host/transport_openssl.c \
                    components/mumble/host/udp_posix.c $(MUMBLE_SRCS)
$(HOST_BUILD)/station_cli: $(STATION_CLI_SRCS) $(OPUS_OBJS) | $(HOST_BUILD)
	@test -n "$(OPENSSL_DIR)" || { echo "openssl@3 not found: brew install openssl@3"; exit 1; }
	@$(HOST_CC) $(HOST_CFLAGS) $(MUMBLE_CFLAGS) -Icomponents/station/include -Icomponents/audio \
	   -I$(OPUS_SRC_DIR)/include -I$(OPENSSL_DIR)/include -o $@ $(filter %.c,$^) $(OPUS_OBJS) \
	   -L$(OPENSSL_DIR)/lib -lssl -lcrypto -lm

# A listener joins a channel through its button; a talker joins the same way,
# speaks two seconds of tone through the PTT gate; the listener decodes it.
host-voice: $(HOST_BUILD)/station_cli
	@$(HOST_BUILD)/station_cli $(MUMBLE_SERVER) -u ntrak-ear -b 1 --listen 9 > $(HOST_BUILD)/voice-listen.log 2>&1 & \
	 pid=$$!; sleep 3; \
	 $(HOST_BUILD)/station_cli $(MUMBLE_SERVER) -u ntrak-mouth -b 1 --talk 2 > $(HOST_BUILD)/voice-talk.log 2>&1 \
	   || { echo "talker failed:"; cat $(HOST_BUILD)/voice-talk.log; kill $$pid 2>/dev/null; exit 1; }; \
	 wait $$pid; \
	 n=$$(grep -oE 'audible frames: [0-9]+' $(HOST_BUILD)/voice-listen.log | grep -oE '[0-9]+$$'); \
	 if [ -n "$$n" ] && [ "$$n" -ge 80 ]; then echo "host-voice: $$n audible frames decoded by the listener (talker sent 2 s)"; \
	 else echo "host-voice FAILED:"; cat $(HOST_BUILD)/voice-listen.log; cat $(HOST_BUILD)/voice-talk.log; exit 1; fi

# Two clients in one channel on a real server: one sends 25 fake voice packets,
# the other counts what the server relays - and that they arrived over UDP,
# which means OCB2 round-tripped through the server both ways. No codec involved.
host-itest: $(HOST_BUILD)/mumble_cli
	@$(HOST_BUILD)/mumble_cli $(MUMBLE_SERVER) -u ntrak-listen -j "$(MUMBLE_CHANNEL)" -l 6 > $(HOST_BUILD)/itest-listen.log 2>&1 & \
	 pid=$$!; sleep 2; \
	 $(HOST_BUILD)/mumble_cli $(MUMBLE_SERVER) -u ntrak-send -j "$(MUMBLE_CHANNEL)" -s 25 > $(HOST_BUILD)/itest-send.log 2>&1 \
	   || { echo "sender failed:"; cat $(HOST_BUILD)/itest-send.log; kill $$pid 2>/dev/null; exit 1; }; \
	 wait $$pid; \
	 if grep -q "voice packets received: 25 (from 1 sessions), 25 via udp" $(HOST_BUILD)/itest-listen.log; then \
	   echo "host-itest: 25/25 voice packets relayed over UDP (OCB2) through $(MUMBLE_SERVER) (\"$(MUMBLE_CHANNEL)\")"; \
	 else echo "host-itest FAILED:"; cat $(HOST_BUILD)/itest-listen.log; exit 1; fi

# ---- the UI simulator: the real screens on SDL, driven by a fake station ----
$(HOST_BUILD)/lvgl/%.o: $(LVGL_DIR)/src/%.c components/ui/lv_conf.h
	@mkdir -p $(dir $@)
	@$(HOST_CC) -std=gnu17 -O1 -w $(LVGL_CFLAGS) -c -o $@ $<

$(HOST_BUILD)/ui_sim: components/ui/host/ui_sim.c $(UI_SRCS) $(LVGL_OBJS) components/ui/lv_conf.h | $(HOST_BUILD)
	@test -n "$(LVGL_SRCS)" || { echo "LVGL not fetched yet: make build (or idf.py reconfigure) first"; exit 1; }
	@$(HOST_CC) $(HOST_CFLAGS) $(UI_CFLAGS) $(LVGL_CFLAGS) -o $@ $(filter %.c,$^) $(LVGL_OBJS) $(shell sdl2-config --libs)

ui-sim: $(HOST_BUILD)/ui_sim
	@$(HOST_BUILD)/ui_sim --logo components/ui/splash_logo.bin

# ---- the Mac station: the whole thing minus hardware, as a program and an .app ----
MAC_BIN  := $(HOST_BUILD)/ntrak-comms
MAC_APP  := $(HOST_BUILD)/NTrak Comms.app
CJSON_SRC := $(IDF_PATH)/components/json/cJSON/cJSON.c
MAC_SRCS := components/station/host/station_mac.c components/station/station_core.c \
            components/station/station_bridge.c components/station/station_discover.c components/audio/audio_pipeline.c components/audio/audio_aec.c components/audio/audio_gate.c \
            components/station/station_web_api.c components/station/host/station_web_mac.c $(CJSON_SRC) \
            components/station/station_syslog.c \
            components/audio/codec_libopus.c components/mumble/host/transport_openssl.c \
            components/mumble/host/udp_posix.c $(MUMBLE_SRCS) $(UI_SRCS)

$(MAC_BIN): $(MAC_SRCS) $(LVGL_OBJS) $(OPUS_OBJS) components/ui/lv_conf.h | $(HOST_BUILD)
	@test -n "$(OPENSSL_DIR)" || { echo "openssl@3 not found: brew install openssl@3"; exit 1; }
	@test -f "$(CJSON_SRC)" || { echo "cJSON not found at $(CJSON_SRC): the Mac build borrows it from ESP-IDF (IDF_PATH)"; exit 1; }
	@$(HOST_CC) $(HOST_CFLAGS) $(MUMBLE_CFLAGS) $(UI_CFLAGS) $(LVGL_CFLAGS) -Icomponents/station/include -Icomponents/station \
	   -I$(IDF_PATH)/components/json/cJSON -Wno-unused-function \
	   -DNTRAK_VERSION='"$(shell git describe --tags --always --dirty 2>/dev/null || echo dev)"' \
	   -Icomponents/audio -I$(OPUS_SRC_DIR)/include -I$(OPENSSL_DIR)/include -o $@ $(filter %.c,$^) \
	   $(LVGL_OBJS) $(OPUS_OBJS) $(shell sdl2-config --libs) -L$(OPENSSL_DIR)/lib -lssl -lcrypto -lm -lpthread

mac: $(MAC_BIN)

# The bundle: binary, logo, icon from the logo, plist with the microphone usage
# string. Ad-hoc signed so Gatekeeper is quiet; links SDL2 and OpenSSL from
# Homebrew, so it runs on a Mac that has them.
mac-app: $(MAC_BIN)
	@rm -rf "$(MAC_APP)" && mkdir -p "$(MAC_APP)/Contents/MacOS" "$(MAC_APP)/Contents/Resources"
	@cp $(MAC_BIN) "$(MAC_APP)/Contents/MacOS/ntrak-comms"
	@cp components/ui/splash_logo.bin components/station/web/index.html components/station/web/logo.jpg "$(MAC_APP)/Contents/Resources/"
	@cp tools/mac/Info.plist "$(MAC_APP)/Contents/"
	@.venv/bin/python tools/mac_icon.py $(HOST_BUILD)/mac/icon.iconset >/dev/null
	@iconutil -c icns $(HOST_BUILD)/mac/icon.iconset -o "$(MAC_APP)/Contents/Resources/icon.icns"
	@codesign -s - --force --deep "$(MAC_APP)" 2>/dev/null || true
	@echo "built: $(MAC_APP)   (open it, or: make mac-run)"

# Runs the app with the repo's stations.csv if there is one, else ~/.ntrak-comms/stations.csv.
mac-run: mac-app
	@if [ -f stations.csv ]; then open "$(MAC_APP)" --args --csv "$(CURDIR)/stations.csv"; else open "$(MAC_APP)"; fi

# Headless tour of every screen -> build-host/shots/*.png
ui-shots: $(HOST_BUILD)/ui_sim
	@rm -rf $(HOST_BUILD)/shots && mkdir -p $(HOST_BUILD)/shots
	@SDL_VIDEODRIVER=dummy $(HOST_BUILD)/ui_sim --logo components/ui/splash_logo.bin --shots $(HOST_BUILD)/shots
	@for f in $(HOST_BUILD)/shots/*.bmp; do sips -s format png "$$f" --out "$${f%.bmp}.png" >/dev/null && rm "$$f"; done
	@ls $(HOST_BUILD)/shots

logo:
	@.venv/bin/python tools/logo2bin.py
	@.venv/bin/python tools/web_logo.py

$(HOST_BUILD):
	@mkdir -p $@
