# Slop ELF Updater Makefile
# Supports both PS5 cross-compilation (via ps5-payload-sdk) and native Linux host testing.

PS5_HOST ?= ps5
PS5_PORT ?= 9021
PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk

TARGET_PS5  := slop-elf-updater.elf
TARGET_HOST := slop-elf-updater-host

SRCS := src/main.c src/util.c src/json.c src/github.c src/disk.c src/state.c src/server.c
HDRS := src/app.h src/selfupdate.inc src/community.inc src/community_json.h src/update_all.inc src/disk.h src/json.h src/ca_bundle.h src/web_ui.h

COMMON_CFLAGS := -std=gnu11 -O2 -Wall -Wextra -Isrc

.PHONY: all ps5 host test test-js deploy clean web_ui community pldmgr-repo

# GitHub account hosting slop-elf-updater, e.g. make ps5 GITHUB_OWNER=myname
GITHUB_OWNER ?=
ifneq ($(GITHUB_OWNER),)
COMMON_CFLAGS += -DGITHUB_OWNER=\"$(GITHUB_OWNER)\"
endif

all: ps5

src/web_ui.h: web/index.html tools/gen_web_ui.py
	python3 tools/gen_web_ui.py web/index.html src/web_ui.h

src/community_json.h: community.json tools/gen_community.py
	python3 tools/gen_community.py community.json src/community_json.h

community: src/community_json.h

# Refresh payloads.json (Payload Manager third-party repository manifest) from the built ELF.
pldmgr-repo: $(TARGET_PS5)
	$(PS5_PAYLOAD_SDK)/bin/prospero-strip $(TARGET_PS5) 2>/dev/null || true
	python3 tools/update_pldmgr_repo.py --elf $(TARGET_PS5) $(if $(GITHUB_OWNER),--owner $(GITHUB_OWNER),) --allow-placeholder

web_ui: src/web_ui.h

# --- PS5 ELF Payload build (ps5-payload-sdk) ---
ps5: src/web_ui.h src/community_json.h
	@if [ ! -f "$(PS5_PAYLOAD_SDK)/toolchain/prospero.mk" ]; then \
		echo "ERROR: PS5_PAYLOAD_SDK ($(PS5_PAYLOAD_SDK)) not found. Set PS5_PAYLOAD_SDK=/path/to/ps5-payload-sdk"; \
		exit 1; \
	fi
	$(MAKE) -f Makefile _build_ps5 PS5_PAYLOAD_SDK="$(PS5_PAYLOAD_SDK)"

ifdef PS5_PAYLOAD_SDK
ifneq ($(wildcard $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk),)
include $(PS5_PAYLOAD_SDK)/toolchain/prospero.mk
endif
endif

PS5_HB := $(PS5_PAYLOAD_SDK)/target/user/homebrew
PS5_CFLAGS := $(COMMON_CFLAGS) -DCURL_STATICLIB -I$(PS5_HB)/include
PS5_LDFLAGS := -L$(PS5_HB)/lib -lcurl -lpsl -lssl -lcrypto -lzstd -lz -lpthread -Wl,--wrap=pthread_create

_build_ps5: $(TARGET_PS5)

$(TARGET_PS5): $(SRCS) $(HDRS)
	$(CC) $(PS5_CFLAGS) -o $@ $(SRCS) $(PS5_LDFLAGS)

# --- Native Linux host build (for testing) ---
HOST_CC ?= gcc
HOST_CFLAGS := $(COMMON_CFLAGS) -g
HOST_LDFLAGS := -lcurl -lcrypto -lpthread

host: $(TARGET_HOST)

$(TARGET_HOST): $(SRCS) $(HDRS)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(SRCS) $(HOST_LDFLAGS)

test-js:
	python3 tests/check_web_js.py web/index.html

test: test-js
	$(MAKE) -f Makefile host
	python3 tests/test_http.py ./$(TARGET_HOST)
	python3 tests/test_v103.py ./$(TARGET_HOST)
	python3 tests/test_v104.py ./$(TARGET_HOST)
	python3 tests/test_v105.py ./$(TARGET_HOST)
	python3 tests/test_v106.py ./$(TARGET_HOST)
	python3 tests/test_v107.py ./$(TARGET_HOST)
	python3 tests/test_v109.py ./$(TARGET_HOST)
	node tests/test_ui.js
	python3 tests/run_sanitize.py
	python3 tests/run_tests.py ./$(TARGET_HOST)

deploy: $(TARGET_PS5)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(TARGET_PS5)

clean:
	rm -f $(TARGET_PS5) $(TARGET_HOST) ps5-payload-updater.elf ps5-payload-updater-host
