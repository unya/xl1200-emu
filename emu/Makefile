CC ?= gcc
CFLAGS := -std=c11 -Wall -Wextra -Werror -O2 -g -Iinclude
LDFLAGS := -lm

SDL3_CFLAGS := $(shell pkg-config --cflags sdl3 2>/dev/null)
SDL3_LIBS := $(shell pkg-config --libs sdl3 2>/dev/null)

CFLAGS += $(SDL3_CFLAGS)
LDFLAGS += $(SDL3_LIBS)

SRC_DIR := src
TEST_DIR := tests
BUILD_DIR := build
OBJ_DIR := $(BUILD_DIR)/obj

ALL_SRCS := $(sort $(wildcard $(SRC_DIR)/*.c))
LIB_SRCS := $(filter-out $(SRC_DIR)/main.c $(SRC_DIR)/fep_convert.c,$(ALL_SRCS))
LIB_OBJS := $(patsubst $(SRC_DIR)/%.c,$(OBJ_DIR)/%.o,$(LIB_SRCS))
MAIN_OBJ := $(OBJ_DIR)/main.o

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
	$(BUILD_DIR)/test_fep_convert \
	$(BUILD_DIR)/test_debug_ctl

.PHONY: all test test-e2e clean

all: $(TARGET) $(CONVERT_TARGET)

$(TARGET): $(MAIN_OBJ) $(LIB_OBJS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(CONVERT_TARGET): $(SRC_DIR)/fep_convert.c | $(BUILD_DIR)
	$(CC) -std=c11 -D_FILE_OFFSET_BITS=64 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -O2 -g -o $@ $<

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c include/ivory_emu.h include/ivory_hw.h | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/test_loader: $(TEST_DIR)/test_loader.c $(OBJ_DIR)/loader.o include/ivory_emu.h include/ivory_hw.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_loader.c $(OBJ_DIR)/loader.o -lm

$(BUILD_DIR)/test_mem: $(TEST_DIR)/test_mem.c $(OBJ_DIR)/mem.o include/ivory_emu.h include/ivory_hw.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_mem.c $(OBJ_DIR)/mem.o -lm

$(BUILD_DIR)/test_cpu_core: $(TEST_DIR)/test_cpu_core.c $(OBJ_DIR)/cpu.o $(OBJ_DIR)/isa_call.o $(OBJ_DIR)/isa_sys.o include/ivory_emu.h include/ivory_hw.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_cpu_core.c $(OBJ_DIR)/cpu.o $(OBJ_DIR)/isa_call.o $(OBJ_DIR)/isa_sys.o -lm

$(BUILD_DIR)/test_isa_ops: $(TEST_DIR)/test_isa_ops.c $(OBJ_DIR)/isa_stack.o $(OBJ_DIR)/isa_arith.o $(OBJ_DIR)/isa_lisp.o include/ivory_emu.h include/ivory_hw.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_isa_ops.c $(OBJ_DIR)/isa_stack.o $(OBJ_DIR)/isa_arith.o $(OBJ_DIR)/isa_lisp.o -lm

$(BUILD_DIR)/test_merlin: $(TEST_DIR)/test_merlin.c $(OBJ_DIR)/merlin.o $(OBJ_DIR)/nvram_mk48t02.o $(OBJ_DIR)/scsi_wd33c93.o $(OBJ_DIR)/eth_82586.o include/ivory_emu.h include/ivory_hw.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_merlin.c $(OBJ_DIR)/merlin.o $(OBJ_DIR)/nvram_mk48t02.o $(OBJ_DIR)/scsi_wd33c93.o $(OBJ_DIR)/eth_82586.o -lm

$(BUILD_DIR)/test_eth: $(TEST_DIR)/test_eth.c $(OBJ_DIR)/eth_82586.o include/ivory_emu.h include/ivory_hw.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_eth.c $(OBJ_DIR)/eth_82586.o -lm

$(BUILD_DIR)/test_console: $(TEST_DIR)/test_console.c $(OBJ_DIR)/console_hw.o $(OBJ_DIR)/sdl_console.o include/ivory_emu.h include/ivory_hw.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_console.c $(OBJ_DIR)/console_hw.o $(OBJ_DIR)/sdl_console.o $(LDFLAGS)

$(BUILD_DIR)/test_fep_convert: $(TEST_DIR)/test_fep_convert.c $(SRC_DIR)/fep_convert.c | $(BUILD_DIR)
	$(CC) -std=c11 -D_FILE_OFFSET_BITS=64 -D_POSIX_C_SOURCE=200809L -DFEP_CONVERT_NO_MAIN -Wall -Wextra -Werror -O2 -g -o $@ $(TEST_DIR)/test_fep_convert.c $(SRC_DIR)/fep_convert.c

$(BUILD_DIR)/test_debug_ctl: $(TEST_DIR)/test_debug_ctl.c $(LIB_OBJS) include/ivory_emu.h include/ivory_hw.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_debug_ctl.c $(LIB_OBJS) $(LDFLAGS)

$(BUILD_DIR) $(OBJ_DIR):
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
