CC ?= gcc
CFLAGS := -std=c11 -Wall -Wextra -Werror -O2 -g -Iinclude
LDFLAGS :=

SDL3_CFLAGS := $(shell pkg-config --cflags sdl3 2>/dev/null)
SDL3_LIBS := $(shell pkg-config --libs sdl3 2>/dev/null)

CFLAGS += $(SDL3_CFLAGS)
LDFLAGS += $(SDL3_LIBS)

SRC_DIR := src
TEST_DIR := tests
BUILD_DIR := build
OBJ_DIR := $(BUILD_DIR)/obj

# Automatically pick up all emulator library modules in src/ (excluding main.c).
# Expected Wave 2 modules:
#   mem.c, cpu.c, isa_stack.c, isa_arith.c, isa_lisp.c, isa_call.c, isa_sys.c,
#   merlin.c, nvram_mk48t02.c, scsi_wd33c93.c, console_hw.c, sdl_console.c
ALL_SRCS := $(sort $(wildcard $(SRC_DIR)/*.c))
LIB_SRCS := $(filter-out $(SRC_DIR)/main.c,$(ALL_SRCS))
LIB_OBJS := $(patsubst $(SRC_DIR)/%.c,$(OBJ_DIR)/%.o,$(LIB_SRCS))
MAIN_OBJ := $(OBJ_DIR)/main.o

TARGET := $(BUILD_DIR)/ivory-xl1200

TEST_SRCS := $(sort $(wildcard $(TEST_DIR)/test_*.c))
TEST_BINS := $(patsubst $(TEST_DIR)/%.c,$(BUILD_DIR)/%,$(TEST_SRCS))

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(MAIN_OBJ) $(LIB_OBJS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS)

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c include/ivory_emu.h include/ivory_hw.h | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/test_%: $(TEST_DIR)/test_%.c $(LIB_OBJS) include/ivory_emu.h include/ivory_hw.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $< $(LIB_OBJS) $(LDFLAGS)

$(BUILD_DIR) $(OBJ_DIR):
	mkdir -p $@

test: $(TEST_BINS)
	@for t in $(TEST_BINS); do \
		echo "=== Running $$t ==="; \
		./$$t || exit 1; \
	done

clean:
	rm -rf $(BUILD_DIR)
