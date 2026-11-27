CC ?= gcc
SHELL_OPT_FLAGS ?= -O2
# Allow -march=native/-mtune=native inside Nix devShells (otherwise cc-wrapper strips them)
export NIX_ENFORCE_NO_NATIVE := 0
CORE_OPT_FLAGS ?= -O3 -march=native -mtune=native -funroll-loops
CFLAGS := -std=c11 -Wall -Wextra -Werror $(SHELL_OPT_FLAGS) -g -fPIC -Iinclude
CORE_CFLAGS := -std=c11 -Wall -Wextra -Werror $(CORE_OPT_FLAGS) -g -fPIC -fvisibility=hidden -flto=auto -ffat-lto-objects -Iinclude
LDFLAGS := -lm -pthread

SDL3_CFLAGS := $(shell pkg-config --cflags sdl3 2>/dev/null)
SDL3_LIBS := $(shell pkg-config --libs sdl3 2>/dev/null)
SLIRP_CFLAGS := $(shell pkg-config --cflags slirp 2>/dev/null)
SLIRP_LIBS := $(shell pkg-config --libs slirp 2>/dev/null)

CFLAGS += $(SDL3_CFLAGS)
LDFLAGS += $(SDL3_LIBS)
ifneq ($(strip $(SLIRP_LIBS)),)
CFLAGS += -DHAVE_LIBSLIRP=1 $(SLIRP_CFLAGS)
LDFLAGS += $(SLIRP_LIBS)
endif

SRC_DIR := src
TEST_DIR := tests
BUILD_DIR := build
OBJ_DIR := $(BUILD_DIR)/obj
CORE_OBJ_DIR := $(OBJ_DIR)/core
TEST_OBJ_DIR := $(OBJ_DIR)/test

HEADERS := \
	include/ivory_hw.h \
	include/ivory_emu.h \
	include/ivory_core_api.h \
	include/ivory_snapshot.h \
	include/ivory_keymap.h

CORE_SRCS := \
	$(SRC_DIR)/mem.c \
	$(SRC_DIR)/cpu.c \
	$(SRC_DIR)/isa_stack.c \
	$(SRC_DIR)/isa_arith.c \
	$(SRC_DIR)/isa_lisp.c \
	$(SRC_DIR)/isa_call.c \
	$(SRC_DIR)/isa_sys.c \
	$(SRC_DIR)/merlin.c \
	$(SRC_DIR)/nvram_mk48t02.c \
	$(SRC_DIR)/scsi_wd33c93.c \
	$(SRC_DIR)/eth_82586.c \
	$(SRC_DIR)/console_hw.c \
	$(SRC_DIR)/fpa_w3x64.c \
	$(SRC_DIR)/core_api.c

SHELL_SRCS := \
	$(SRC_DIR)/main.c \
	$(SRC_DIR)/loader.c \
	$(SRC_DIR)/sdl_console.c \
	$(SRC_DIR)/keymap.c \
	$(SRC_DIR)/debug_ctl.c \
	$(SRC_DIR)/snapshot.c \
	$(SRC_DIR)/core_loader.c \
	$(SRC_DIR)/eth_slirp.c

CORE_OBJS := $(patsubst $(SRC_DIR)/%.c,$(CORE_OBJ_DIR)/%.o,$(CORE_SRCS))
SHELL_OBJS := $(patsubst $(SRC_DIR)/%.c,$(OBJ_DIR)/%.o,$(SHELL_SRCS))

CORE_SO := $(BUILD_DIR)/libivory_core.so
TARGET := $(BUILD_DIR)/ivory-xl1200
CONVERT_TARGET := $(BUILD_DIR)/ivory-fep-convert

TEST_BINS := \
	$(BUILD_DIR)/test_loader \
	$(BUILD_DIR)/test_mem \
	$(BUILD_DIR)/test_cpu_core \
	$(BUILD_DIR)/test_isa_ops \
	$(BUILD_DIR)/test_merlin \
	$(BUILD_DIR)/test_eth \
	$(BUILD_DIR)/test_console \
	$(BUILD_DIR)/test_keymap \
	$(BUILD_DIR)/test_fep_convert \
	$(BUILD_DIR)/test_debug_ctl \
	$(BUILD_DIR)/test_snapshot_reload

.PHONY: all core test test-e2e clean

core: $(CORE_SO)

all: $(CORE_SO) $(TARGET) $(CONVERT_TARGET)

$(CORE_SO): $(CORE_OBJS) | $(BUILD_DIR)
	$(CC) -shared $(CORE_OPT_FLAGS) -g -flto=auto -o $@ $^ -lm

$(TARGET): $(SHELL_OBJS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(SHELL_OBJS) -ldl $(LDFLAGS)

$(CONVERT_TARGET): $(SRC_DIR)/fep_convert.c | $(BUILD_DIR)
	$(CC) -std=c11 -D_FILE_OFFSET_BITS=64 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O2 -g -o $@ $<

$(CORE_OBJ_DIR)/%.o: $(SRC_DIR)/%.c $(HEADERS) | $(CORE_OBJ_DIR)
	$(CC) $(CORE_CFLAGS) -c -o $@ $<

$(TEST_OBJ_DIR)/%.o: $(SRC_DIR)/%.c $(HEADERS) | $(TEST_OBJ_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c $(HEADERS) | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/test_loader: $(TEST_DIR)/test_loader.c $(TEST_OBJ_DIR)/loader.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_loader.c $(TEST_OBJ_DIR)/loader.o -lm -pthread

$(BUILD_DIR)/test_mem: $(TEST_DIR)/test_mem.c $(TEST_OBJ_DIR)/mem.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_mem.c $(TEST_OBJ_DIR)/mem.o -lm -pthread

$(BUILD_DIR)/test_cpu_core: $(TEST_DIR)/test_cpu_core.c $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_cpu_core.c $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o -lm -pthread

$(BUILD_DIR)/test_isa_ops: $(TEST_DIR)/test_isa_ops.c $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_isa_ops.c $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/fpa_w3x64.o -lm -pthread

$(BUILD_DIR)/test_merlin: $(TEST_DIR)/test_merlin.c $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_merlin.c $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o -lm -pthread

$(BUILD_DIR)/test_eth: $(TEST_DIR)/test_eth.c $(TEST_OBJ_DIR)/eth_82586.o $(OBJ_DIR)/eth_slirp.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_eth.c $(TEST_OBJ_DIR)/eth_82586.o $(OBJ_DIR)/eth_slirp.o $(LDFLAGS)

$(BUILD_DIR)/test_console: $(TEST_DIR)/test_console.c $(TEST_OBJ_DIR)/console_hw.o $(TEST_OBJ_DIR)/sdl_console.o $(TEST_OBJ_DIR)/keymap.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_console.c $(TEST_OBJ_DIR)/console_hw.o $(TEST_OBJ_DIR)/sdl_console.o $(TEST_OBJ_DIR)/keymap.o $(LDFLAGS)

$(BUILD_DIR)/test_keymap: $(TEST_DIR)/test_keymap.c $(TEST_OBJ_DIR)/keymap.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_keymap.c $(TEST_OBJ_DIR)/keymap.o -lm -pthread

$(BUILD_DIR)/test_fep_convert: $(TEST_DIR)/test_fep_convert.c $(SRC_DIR)/fep_convert.c | $(BUILD_DIR)
	$(CC) -std=c11 -D_FILE_OFFSET_BITS=64 -D_POSIX_C_SOURCE=200809L -DFEP_CONVERT_NO_MAIN -Wall -Wextra -Werror -O2 -g -o $@ $(TEST_DIR)/test_fep_convert.c $(SRC_DIR)/fep_convert.c

$(BUILD_DIR)/test_debug_ctl: $(TEST_DIR)/test_debug_ctl.c $(OBJ_DIR)/debug_ctl.o $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/sdl_console.o $(OBJ_DIR)/keymap.o $(CORE_SO) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_debug_ctl.c $(OBJ_DIR)/debug_ctl.o $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/sdl_console.o $(OBJ_DIR)/keymap.o -ldl $(LDFLAGS)

$(BUILD_DIR)/test_snapshot_reload: $(TEST_DIR)/test_snapshot_reload.c $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(CORE_SO) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_snapshot_reload.c $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o -ldl -lm -pthread

$(BUILD_DIR) $(OBJ_DIR) $(CORE_OBJ_DIR) $(TEST_OBJ_DIR):
	mkdir -p $@

test: $(TEST_BINS)
	@for t in $(TEST_BINS); do \
		echo "=== Running $$t ==="; \
		./$$t || exit 1; \
	done

test-e2e: all
	./$(TEST_DIR)/test_e2e_puppet.sh

clean:
	rm -rf $(BUILD_DIR)
