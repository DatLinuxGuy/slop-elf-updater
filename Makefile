# Slop ELF Updater Makefile
# Supports both PS5 cross-compilation (via ps5-payload-sdk) and native Linux host testing.

PS5_HOST ?= ps5
PS5_PORT ?= 9021
PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk

TARGET_PS5  := slop-elf-updater.elf
TARGET_HOST := slop-elf-updater-host

SRCS := src/main.c src/util.c src/json.c src/github.c src/disk.c src/state.c src/server.c src/rar_extract.c src/rar_install.c
HDRS := src/rar_extract.h src/app.h src/selfupdate.inc src/community.inc src/themes.inc src/community_json.h src/update_all.inc src/disk.h src/json.h src/ca_bundle.h src/web_ui.h

COMMON_CFLAGS := -std=gnu11 -O2 -Wall -Wextra -Isrc

.PHONY: all ps5 host test test-js deploy clean web_ui community pldmgr-repo

# Vendored UnRAR library (third_party/unrar, see NOTICE.txt there) for .rar release assets.
UNRAR_DIR := third_party/unrar
UNRAR_NAMES := rar strlist strfn pathfn smallfn global file filefn filcreat archive arcread unicode \
	system crypt crc rawread encname resource match timefn rdwrfn consio options errhnd rarvm \
	secpassword rijndael getbits sha1 sha256 blake2s hash extinfo extract volume list find unpack \
	headers threadpool rs16 cmddata ui largepage filestr scantree dll qopen
UNRAR_SRCS := $(addprefix $(UNRAR_DIR)/,$(addsuffix .cpp,$(UNRAR_NAMES)))
UNRAR_HDRS := $(wildcard $(UNRAR_DIR)/*.hpp)
UNRAR_CXXFLAGS := -O2 -std=c++11 -w -D_FILE_OFFSET_BITS=64 -D_LARGEFILE_SOURCE -DRARDLL
BUILD_DIR := build
HOST_UNRAR_OBJS := $(addprefix $(BUILD_DIR)/host/,$(addsuffix .o,$(UNRAR_NAMES)))
PS5_UNRAR_OBJS := $(addprefix $(BUILD_DIR)/ps5/,$(addsuffix .o,$(UNRAR_NAMES))) $(BUILD_DIR)/ps5/cpu_model_stub.o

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

$(BUILD_DIR)/ps5/%.o: $(UNRAR_DIR)/%.cpp $(UNRAR_HDRS)
	@mkdir -p $(dir $@)
	$(CXX) $(UNRAR_CXXFLAGS) -c $< -o $@

PS5_OBJS := $(addprefix $(BUILD_DIR)/ps5/,$(notdir $(SRCS:.c=.o)))

$(BUILD_DIR)/ps5/cpu_model_stub.o: $(UNRAR_DIR)/cpu_model_stub.c
	@mkdir -p $(dir $@)
	$(CC) -O2 -c $< -o $@

$(BUILD_DIR)/ps5/%.o: src/%.c $(HDRS)
	@mkdir -p $(dir $@)
	$(CC) $(PS5_CFLAGS) -c $< -o $@

$(TARGET_PS5): $(PS5_OBJS) $(PS5_UNRAR_OBJS)
	$(CXX) -o $@ $(PS5_OBJS) $(PS5_UNRAR_OBJS) $(PS5_LDFLAGS)

# --- Native Linux host build (for testing) ---
HOST_CC ?= gcc
HOST_CXX ?= g++
HOST_CFLAGS := $(COMMON_CFLAGS) -g
HOST_LDFLAGS := -lcurl -lcrypto -lpthread -lstdc++

host: $(TARGET_HOST)

$(BUILD_DIR)/host/%.o: $(UNRAR_DIR)/%.cpp $(UNRAR_HDRS)
	@mkdir -p $(dir $@)
	$(HOST_CXX) $(UNRAR_CXXFLAGS) -g -c $< -o $@

HOST_OBJS := $(addprefix $(BUILD_DIR)/host/,$(notdir $(SRCS:.c=.o)))

$(BUILD_DIR)/host/%.o: src/%.c $(HDRS)
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_CFLAGS) -c $< -o $@

$(TARGET_HOST): $(HOST_OBJS) $(HOST_UNRAR_OBJS)
	$(HOST_CXX) -o $@ $(HOST_OBJS) $(HOST_UNRAR_OBJS) $(HOST_LDFLAGS)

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
	python3 tests/test_v201.py ./$(TARGET_HOST)
	python3 tests/test_rar.py ./$(TARGET_HOST)
	python3 tests/test_themes.py ./$(TARGET_HOST)
	node tests/test_ui.js
	python3 tests/run_sanitize.py
	python3 tests/run_tests.py ./$(TARGET_HOST)

deploy: $(TARGET_PS5)
	$(PS5_DEPLOY) -h $(PS5_HOST) -p $(PS5_PORT) $(TARGET_PS5)

clean:
	rm -rf $(BUILD_DIR)
	rm -f $(TARGET_PS5) $(TARGET_HOST) ps5-payload-updater.elf ps5-payload-updater-host
