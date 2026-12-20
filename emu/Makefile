TARGET_OS ?= native
ifeq ($(TARGET_OS),windows)
CC ?= x86_64-w64-mingw32-gcc
OBJDUMP ?= x86_64-w64-mingw32-objdump
else
CC ?= gcc
endif
READELF ?= readelf
HOST_OS := $(shell uname -s 2>/dev/null)
HOST_ARCH := $(shell uname -m 2>/dev/null)
TARGET_ARCH ?= $(firstword $(shell $(CC) -dumpmachine 2>/dev/null | cut -d- -f1) $(HOST_ARCH))
X86_64_ARCH := $(if $(filter x86_64 amd64,$(TARGET_ARCH)),1,)
ARM64_ARCH  := $(if $(filter aarch64 arm64,$(TARGET_ARCH)),1,)
ifeq ($(HOST_OS),Darwin)
ifneq ($(X86_64_ARCH),)
ISA_MODE ?= portable
endif
endif
ISA_MODE ?= runtime
SHELL_OPT_FLAGS ?= -O2
PKG_CONFIG ?= pkg-config

ifeq ($(ISA_MODE),portable)
PORTABLE_CFLAGS := -DIVORY_FORCE_PORTABLE=1
else
PORTABLE_CFLAGS :=
endif

V3_TU_FLAGS :=
ASM_ENABLED :=
ARM64_ASM_ENABLED :=
ifneq ($(ISA_MODE),portable)
ifeq ($(TARGET_OS),windows)
ASM_ENABLED := 1
else ifneq ($(X86_64_ARCH),)
ASM_ENABLED := 1
else ifneq ($(ARM64_ARCH),)
ARM64_ASM_ENABLED := 1
endif
endif

ifeq ($(ISA_MODE),runtime)
ifeq ($(TARGET_OS),windows)
V3_TU_FLAGS := -mavx2 -mbmi -mbmi2 -mlzcnt -mpopcnt -mmovbe
else ifneq ($(X86_64_ARCH),)
V3_TU_FLAGS := -mavx2 -mbmi -mbmi2 -mlzcnt -mpopcnt -mmovbe
endif
endif

ifeq ($(TARGET_OS),windows)
CORE_OPT_FLAGS ?= -O3 -funroll-loops
BUILD_DIR := build-win
EXE_EXT := .exe
DLL_EXT := .dll
PIC_FLAGS :=
VIS_FLAGS :=
CORE_LTO_FLAGS :=
CORE_LINK_LTO_FLAGS :=
CORE_EXTRA_CFLAGS := -DIVORY_BUILDING_CORE_DLL=1
OS_EXTRA_CFLAGS :=
DL_LIBS :=
BASE_LDFLAGS := -lm -lws2_32 -liphlpapi -ladvapi32
TEST_BASE_LIBS := -lm
CONVERT_CFLAGS := -std=c11 -Wall -Wextra -Werror -O2 -g -Iinclude
PKG_CONFIG_ENV := $(if $(WIN_PKG_CONFIG_PATH),PKG_CONFIG_PATH="$(WIN_PKG_CONFIG_PATH)",)
else
CC_IS_CLANG := $(if $(findstring __clang__,$(shell $(CC) -dM -E -x c /dev/null 2>/dev/null)),1,)
ifeq ($(ISA_MODE),native)
# Allow -march=native/-mtune=native inside Nix devShells (otherwise cc-wrapper strips them)
export NIX_ENFORCE_NO_NATIVE := 0
ifeq ($(HOST_OS),Darwin)
ifneq ($(ARM64_ARCH),)
CORE_OPT_FLAGS ?= -O3 -mcpu=native -funroll-loops
endif
endif
CORE_OPT_FLAGS ?= -O3 -march=native -mtune=native -funroll-loops
else
CORE_OPT_FLAGS ?= -O3 -funroll-loops
endif
BUILD_DIR := build
EXE_EXT :=
DLL_EXT := .so
PIC_FLAGS := -fPIC
VIS_FLAGS := -fvisibility=hidden
ifneq ($(CC_IS_CLANG),)
CORE_LTO_FLAGS ?= -flto
CORE_LINK_LTO_FLAGS ?= -flto
else
CORE_LTO_FLAGS ?= -flto=auto -ffat-lto-objects
CORE_LINK_LTO_FLAGS ?= -flto=auto
endif
CORE_EXTRA_CFLAGS :=
ifeq ($(HOST_OS),Darwin)
OS_EXTRA_CFLAGS := -D_DARWIN_C_SOURCE
DL_LIBS :=
else
OS_EXTRA_CFLAGS :=
DL_LIBS := -ldl
endif
BASE_LDFLAGS := -lm -pthread
TEST_BASE_LIBS := -lm -pthread
CONVERT_CFLAGS := -std=c11 -D_FILE_OFFSET_BITS=64 -D_POSIX_C_SOURCE=200809L $(OS_EXTRA_CFLAGS) -Wall -Wextra -Werror -O2 -g -Iinclude
PKG_CONFIG_ENV :=
endif

ifeq ($(ISA_MODE),portable)
CORE_OPT_FLAGS := -O3 -funroll-loops $(PORTABLE_CFLAGS)
endif

CFLAGS := -std=c11 -Wall -Wextra -Werror $(SHELL_OPT_FLAGS) -g $(PIC_FLAGS) $(PORTABLE_CFLAGS) $(OS_EXTRA_CFLAGS) -Iinclude -Ivendor/s7 -Ivendor/microui
CORE_CFLAGS := -std=c11 -Wall -Wextra -Werror $(CORE_OPT_FLAGS) -g $(PIC_FLAGS) $(VIS_FLAGS) $(CORE_LTO_FLAGS) $(CORE_EXTRA_CFLAGS) $(OS_EXTRA_CFLAGS) -Iinclude
S7_CFLAGS := -std=c11 $(SHELL_OPT_FLAGS) -g $(PIC_FLAGS) -DWITH_MAIN=0 -DWITH_C_LOADER=0 -DDISABLE_DEPRECATED=1
MICROUI_CFLAGS := -std=c11 $(SHELL_OPT_FLAGS) -g $(PIC_FLAGS)

SDL3_CFLAGS := $(shell $(PKG_CONFIG_ENV) $(PKG_CONFIG) --cflags sdl3 2>/dev/null)
SDL3_LIBS := $(shell $(PKG_CONFIG_ENV) $(PKG_CONFIG) --libs sdl3 2>/dev/null)
ifeq ($(TARGET_OS),windows)
SDL3_LIBS := $(filter-out -mwindows,$(SDL3_LIBS))
endif

CFLAGS += $(SDL3_CFLAGS)
LDFLAGS := $(SDL3_LIBS)
HAVE_SLIRP := $(shell $(PKG_CONFIG_ENV) $(PKG_CONFIG) --exists slirp 2>/dev/null && echo 1)
ifeq ($(HAVE_SLIRP),1)
SLIRP_CFLAGS := $(shell $(PKG_CONFIG_ENV) $(PKG_CONFIG) --cflags slirp)
SLIRP_LIBS := $(shell $(PKG_CONFIG_ENV) $(PKG_CONFIG) --libs slirp)
CFLAGS += -DHAVE_LIBSLIRP=1 $(SLIRP_CFLAGS)
LDFLAGS += $(SLIRP_LIBS)
else
SLIRP_CFLAGS :=
SLIRP_LIBS :=
ifneq ($(MAKECMDGOALS),clean)
$(info [NOTE] libslirp not found; building stub (--eth-user disabled))
endif
endif
LDFLAGS += $(BASE_LDFLAGS)

SRC_DIR := src
TEST_DIR := tests
OBJ_DIR := $(BUILD_DIR)/obj
CORE_OBJ_DIR := $(OBJ_DIR)/core
TEST_OBJ_DIR := $(OBJ_DIR)/test
VENDOR_OBJ_DIR := $(OBJ_DIR)/vendor

HEADERS := \
	include/emu_os.h \
	include/emu_io.h \
	include/emu_ipc.h \
	include/ivory_hw.h \
	include/ivory_emu.h \
	include/ivory_audio.h \
	include/ivory_asm_offsets.h \
	include/ivory_jit_x64.h \
	include/ivory_core_api.h \
	include/ivory_snapshot.h \
	include/ivory_keymap.h \
	include/ivory_script.h \
	include/ivory_fep_tools.h \
	include/ivory_serial_host.h \
	include/ivory_ui.h \
	include/ivory_ui_prefs.h \
	include/ivory_ui_wizard.h \
	include/ivory_ui_kbd.h \
	include/ivory_ui_serial_term.h \
	include/ivory_ui_ft_panel.h \
	include/ivory_bug_report.h \
	include/ivory_disasm.h \
	include/ivory_sym_walk.h \
	include/ivory_pv_host.h \
	include/ivory_framethrower.h \
	include/ivory_video_in.h \
	include/ui_font_atlas.h

FT_CORE_SRCS := \
	$(SRC_DIR)/vme_framethrower.c \
	$(SRC_DIR)/ft_hle.c \
	$(SRC_DIR)/ft_asq_lle.c \
	$(SRC_DIR)/ft_asq_jit_x64.c \
	$(SRC_DIR)/ft_dp_simd.c \
	$(SRC_DIR)/ft_fpu_34082.c \
	$(SRC_DIR)/ft_snapshot.c \
	$(SRC_DIR)/ft_avp.c

CORE_SRCS := \
	$(SRC_DIR)/mem.c \
	$(SRC_DIR)/cpu.c \
	$(SRC_DIR)/cpu_decode.c \
	$(SRC_DIR)/cpu_v3_avx2.c \
	$(SRC_DIR)/cpu_arm64_neon.c \
	$(SRC_DIR)/cpu_jit_x64_stubs.c \
	$(SRC_DIR)/cpu_jit_x64.c \
	$(SRC_DIR)/isa_stack.c \
	$(SRC_DIR)/isa_arith.c \
	$(SRC_DIR)/isa_lisp.c \
	$(SRC_DIR)/isa_call.c \
	$(SRC_DIR)/isa_sys.c \
	$(SRC_DIR)/merlin.c \
	$(SRC_DIR)/esdi_dp8466.c \
	$(SRC_DIR)/merlin_io_board.c \
	$(SRC_DIR)/vme_bus.c \
	$(SRC_DIR)/vme_univision.c \
	$(SRC_DIR)/vme_ivpv.c \
	$(SRC_DIR)/vme_ivfb.c \
	$(FT_CORE_SRCS) \
	$(SRC_DIR)/nvram_mk48t02.c \
	$(SRC_DIR)/scsi_wd33c93.c \
	$(SRC_DIR)/eth_82586.c \
	$(SRC_DIR)/console_hw.c \
	$(SRC_DIR)/fpa_w3x64.c \
	$(SRC_DIR)/core_api.c

UI_SRCS := \
	$(SRC_DIR)/ui_workbench.c \
	$(SRC_DIR)/ui_prefs.c \
	$(SRC_DIR)/ui_machine_wizard.c \
	$(SRC_DIR)/ui_kbd_sheet.c \
	$(SRC_DIR)/ui_serial_term.c \
	$(SRC_DIR)/ui_ft_panel.c

SHELL_SRCS := \
	$(SRC_DIR)/main.c \
	$(SRC_DIR)/loader.c \
	$(SRC_DIR)/sdl_console.c \
	$(SRC_DIR)/sdl_audio.c \
	$(UI_SRCS) \
	$(SRC_DIR)/keymap.c \
	$(SRC_DIR)/debug_ctl.c \
	$(SRC_DIR)/emu_ipc.c \
	$(SRC_DIR)/emu_script.c \
	$(SRC_DIR)/serial_host.c \
	$(SRC_DIR)/pv_rpc_host.c \
	$(SRC_DIR)/snapshot.c \
	$(SRC_DIR)/bug_report.c \
	$(SRC_DIR)/ivory_disasm.c \
	$(SRC_DIR)/ivory_sym_walk.c \
	$(SRC_DIR)/core_loader.c \
	$(SRC_DIR)/eth_slirp.c \
	$(SRC_DIR)/eth_tap_linux.c \
	$(SRC_DIR)/eth_chaos_udp.c \
	$(SRC_DIR)/eth_mux.c \
	$(SRC_DIR)/eth_pcap.c \
	$(SRC_DIR)/eth_tap_win.c \
	$(SRC_DIR)/ft_video_in.c

FT_CORE_ASM_OBJS := $(if $(ARM64_ASM_ENABLED),$(CORE_OBJ_DIR)/ft_asq_arm64.o,)
FT_TEST_ASM_OBJS := $(if $(ARM64_ASM_ENABLED),$(TEST_OBJ_DIR)/ft_asq_arm64.o,)

FT_CORE_OBJS := $(patsubst $(SRC_DIR)/%.c,$(CORE_OBJ_DIR)/%.o,$(FT_CORE_SRCS)) $(FT_CORE_ASM_OBJS)
FT_TEST_OBJS := $(patsubst $(SRC_DIR)/%.c,$(TEST_OBJ_DIR)/%.o,$(FT_CORE_SRCS)) $(FT_TEST_ASM_OBJS)

CORE_ASM_OBJS := $(if $(ASM_ENABLED),$(CORE_OBJ_DIR)/cpu_zen4_loop.o,) $(if $(ARM64_ASM_ENABLED),$(CORE_OBJ_DIR)/cpu_arm64_loop.o,)
TEST_ASM_OBJS := $(if $(ASM_ENABLED),$(TEST_OBJ_DIR)/cpu_zen4_loop.o,) $(if $(ARM64_ASM_ENABLED),$(TEST_OBJ_DIR)/cpu_arm64_loop.o,)

CORE_OBJS := $(patsubst $(SRC_DIR)/%.c,$(CORE_OBJ_DIR)/%.o,$(CORE_SRCS)) $(CORE_ASM_OBJS) $(FT_CORE_ASM_OBJS)
UI_OBJS := $(patsubst $(SRC_DIR)/%.c,$(OBJ_DIR)/%.o,$(UI_SRCS))
SHELL_OBJS := $(patsubst $(SRC_DIR)/%.c,$(OBJ_DIR)/%.o,$(SHELL_SRCS)) $(OBJ_DIR)/fep_convert_lib.o $(VENDOR_OBJ_DIR)/s7.o $(VENDOR_OBJ_DIR)/microui.o

CORE_SO := $(BUILD_DIR)/libivory_core$(DLL_EXT)
TARGET := $(BUILD_DIR)/ivory-xl1200$(EXE_EXT)
CONVERT_TARGET := $(BUILD_DIR)/ivory-fep-convert$(EXE_EXT)

TEST_BINS := \
	$(BUILD_DIR)/test_loader$(EXE_EXT) \
	$(BUILD_DIR)/test_mem$(EXE_EXT) \
	$(BUILD_DIR)/test_cpu_core$(EXE_EXT) \
	$(BUILD_DIR)/test_isa_ops$(EXE_EXT) \
	$(BUILD_DIR)/test_merlin$(EXE_EXT) \
	$(BUILD_DIR)/test_esdi$(EXE_EXT) \
	$(BUILD_DIR)/test_multi_io$(EXE_EXT) \
	$(BUILD_DIR)/test_serial_sync_and_slb$(EXE_EXT) \
	$(BUILD_DIR)/test_vme_bus$(EXE_EXT) \
	$(BUILD_DIR)/test_vme_color$(EXE_EXT) \
	$(BUILD_DIR)/test_vme_ivpv$(EXE_EXT) \
	$(BUILD_DIR)/test_vme_framethrower$(EXE_EXT) \
	$(BUILD_DIR)/test_framethrower_asq$(EXE_EXT) \
	$(BUILD_DIR)/test_eth$(EXE_EXT) \
	$(BUILD_DIR)/test_console$(EXE_EXT) \
	$(BUILD_DIR)/test_audio$(EXE_EXT) \
	$(BUILD_DIR)/test_keymap$(EXE_EXT) \
	$(BUILD_DIR)/test_fep_convert$(EXE_EXT) \
	$(BUILD_DIR)/test_debug_ctl$(EXE_EXT) \
	$(BUILD_DIR)/test_snapshot_reload$(EXE_EXT) \
	$(BUILD_DIR)/test_s7_config$(EXE_EXT) \
	$(BUILD_DIR)/test_serial_host$(EXE_EXT) \
	$(BUILD_DIR)/test_ui_workbench$(EXE_EXT) \
	$(BUILD_DIR)/test_bug_report$(EXE_EXT) \
	$(BUILD_DIR)/test_disasm$(EXE_EXT) \
	$(BUILD_DIR)/test_diff_lockstep$(EXE_EXT) \
	$(BUILD_DIR)/test_video_in$(EXE_EXT)

.DEFAULT_GOAL := all
.PHONY: all core tests-build test test-e2e dist-win test-win test-e2e-win check-ft-hygiene test_framethrower_asq test_vme_framethrower test_snapshot_reload clean

all: $(CORE_SO) $(TARGET) $(CONVERT_TARGET)

core: $(CORE_SO)

tests-build: $(TEST_BINS)

test_framethrower_asq: $(BUILD_DIR)/test_framethrower_asq$(EXE_EXT)
test_vme_framethrower: $(BUILD_DIR)/test_vme_framethrower$(EXE_EXT)
test_snapshot_reload: $(BUILD_DIR)/test_snapshot_reload$(EXE_EXT)

check-ft-hygiene: $(FT_CORE_OBJS)
	@if command -v $(READELF) >/dev/null 2>&1; then \
		bad=0; \
		for obj in $(FT_CORE_OBJS); do \
			nz=$$($(READELF) -WS "$$obj" | awk '{ sub(/^[[:space:]]*\[[[:space:]]*[0-9]+\][[:space:]]*/, ""); if (($$1 == ".data" || $$1 == ".bss") && $$5 ~ /[1-9a-fA-F]/) print $$1 "=" $$5 }'); \
			if [ -n "$$nz" ]; then \
				echo "ERROR: writable static state in $$obj: $$nz" >&2; \
				bad=1; \
			fi; \
		done; \
		if [ "$$bad" -ne 0 ]; then exit 1; fi; \
		echo "OK: zero writable .data/.bss across FT_CORE_OBJS"; \
	fi

$(CORE_SO): $(CORE_OBJS) | $(BUILD_DIR)
	$(CC) -shared $(CORE_OPT_FLAGS) -g $(CORE_LINK_LTO_FLAGS) -o $@ $^ -lm

$(TARGET): $(SHELL_OBJS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(SHELL_OBJS) $(DL_LIBS) $(LDFLAGS)

$(CONVERT_TARGET): $(SRC_DIR)/fep_convert.c $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CONVERT_CFLAGS) -o $@ $(SRC_DIR)/fep_convert.c

# Per-TU AVX2/v3 compilation under ISA_MODE=runtime (never leaks ISA flags into baseline CORE_OBJS)
$(CORE_OBJ_DIR)/cpu_v3_avx2.o: $(SRC_DIR)/cpu_v3_avx2.c $(HEADERS) | $(CORE_OBJ_DIR)
	$(CC) $(CORE_CFLAGS) $(V3_TU_FLAGS) $(if $(V3_TU_FLAGS),-fno-lto,) -c -o $@ $<

$(TEST_OBJ_DIR)/cpu_v3_avx2.o: $(SRC_DIR)/cpu_v3_avx2.c $(HEADERS) | $(TEST_OBJ_DIR)
	$(CC) $(CFLAGS) $(V3_TU_FLAGS) -c -o $@ $<

$(CORE_OBJ_DIR)/ft_dp_simd.o: $(SRC_DIR)/ft_dp_simd.c $(SRC_DIR)/ft_internal.h $(HEADERS) | $(CORE_OBJ_DIR)
	$(CC) $(CORE_CFLAGS) $(V3_TU_FLAGS) $(if $(V3_TU_FLAGS),-fno-lto,) -c -o $@ $<

$(TEST_OBJ_DIR)/ft_dp_simd.o: $(SRC_DIR)/ft_dp_simd.c $(SRC_DIR)/ft_internal.h $(HEADERS) | $(TEST_OBJ_DIR)
	$(CC) $(CFLAGS) $(V3_TU_FLAGS) $(if $(V3_TU_FLAGS),-fno-lto,) -c -o $@ $<

$(CORE_OBJ_DIR)/cpu_zen4_loop.o: $(SRC_DIR)/cpu_zen4_loop.S include/ivory_asm_offsets.h $(SRC_DIR)/asm_abi.h | $(CORE_OBJ_DIR)
	$(CC) -Iinclude -I$(SRC_DIR) $(PIC_FLAGS) $(PORTABLE_CFLAGS) -g -c -o $@ $<

$(TEST_OBJ_DIR)/cpu_zen4_loop.o: $(SRC_DIR)/cpu_zen4_loop.S include/ivory_asm_offsets.h $(SRC_DIR)/asm_abi.h | $(TEST_OBJ_DIR)
	$(CC) -Iinclude -I$(SRC_DIR) $(PIC_FLAGS) $(PORTABLE_CFLAGS) -g -c -o $@ $<

$(CORE_OBJ_DIR)/cpu_arm64_loop.o: $(SRC_DIR)/cpu_arm64_loop.S include/ivory_asm_offsets.h $(SRC_DIR)/asm_abi_arm64.h | $(CORE_OBJ_DIR)
	$(CC) -Iinclude -I$(SRC_DIR) $(PIC_FLAGS) $(PORTABLE_CFLAGS) $(CORE_EXTRA_CFLAGS) $(OS_EXTRA_CFLAGS) -g -c -o $@ $<

$(TEST_OBJ_DIR)/cpu_arm64_loop.o: $(SRC_DIR)/cpu_arm64_loop.S include/ivory_asm_offsets.h $(SRC_DIR)/asm_abi_arm64.h | $(TEST_OBJ_DIR)
	$(CC) -Iinclude -I$(SRC_DIR) $(PIC_FLAGS) $(PORTABLE_CFLAGS) $(OS_EXTRA_CFLAGS) -g -c -o $@ $<

$(CORE_OBJ_DIR)/ft_asq_arm64.o: $(SRC_DIR)/ft_asq_arm64.S $(SRC_DIR)/ft_internal.h $(SRC_DIR)/asm_abi_arm64.h | $(CORE_OBJ_DIR)
	$(CC) -Iinclude -I$(SRC_DIR) $(PIC_FLAGS) $(PORTABLE_CFLAGS) $(CORE_EXTRA_CFLAGS) $(OS_EXTRA_CFLAGS) -g -c -o $@ $<

$(TEST_OBJ_DIR)/ft_asq_arm64.o: $(SRC_DIR)/ft_asq_arm64.S $(SRC_DIR)/ft_internal.h $(SRC_DIR)/asm_abi_arm64.h | $(TEST_OBJ_DIR)
	$(CC) -Iinclude -I$(SRC_DIR) $(PIC_FLAGS) $(PORTABLE_CFLAGS) $(OS_EXTRA_CFLAGS) -g -c -o $@ $<

$(OBJ_DIR)/fep_convert_lib.o: $(SRC_DIR)/fep_convert.c $(HEADERS) | $(OBJ_DIR)
	$(CC) $(CFLAGS) -DFEP_CONVERT_NO_MAIN -c -o $@ $<

$(VENDOR_OBJ_DIR)/s7.o: vendor/s7/s7.c vendor/s7/s7.h | $(VENDOR_OBJ_DIR)
	$(CC) $(S7_CFLAGS) -c -o $@ $<

$(VENDOR_OBJ_DIR)/microui.o: vendor/microui/microui.c vendor/microui/microui.h | $(VENDOR_OBJ_DIR)
	$(CC) $(MICROUI_CFLAGS) -c -o $@ $<

$(FT_CORE_OBJS) $(FT_TEST_OBJS): $(SRC_DIR)/ft_internal.h

$(CORE_OBJ_DIR)/%.o: $(SRC_DIR)/%.c $(HEADERS) | $(CORE_OBJ_DIR)
	$(CC) $(CORE_CFLAGS) -c -o $@ $<

$(TEST_OBJ_DIR)/%.o: $(SRC_DIR)/%.c $(HEADERS) | $(TEST_OBJ_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.c $(HEADERS) | $(OBJ_DIR)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD_DIR)/test_loader$(EXE_EXT): $(TEST_DIR)/test_loader.c $(TEST_OBJ_DIR)/loader.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_loader.c $(TEST_OBJ_DIR)/loader.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_mem$(EXE_EXT): $(TEST_DIR)/test_mem.c $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_mem.c $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_cpu_core$(EXE_EXT): $(TEST_DIR)/test_cpu_core.c $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_cpu_core.c $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_isa_ops$(EXE_EXT): $(TEST_DIR)/test_isa_ops.c $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_isa_ops.c $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_merlin$(EXE_EXT): $(TEST_DIR)/test_merlin.c $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_merlin.c $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_esdi$(EXE_EXT): $(TEST_DIR)/test_esdi.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_esdi.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_multi_io$(EXE_EXT): $(TEST_DIR)/test_multi_io.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_multi_io.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_serial_sync_and_slb$(EXE_EXT): $(TEST_DIR)/test_serial_sync_and_slb.c $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(TEST_OBJ_DIR)/sdl_console.o $(TEST_OBJ_DIR)/sdl_audio.o $(TEST_OBJ_DIR)/keymap.o $(OBJ_DIR)/serial_host.o $(OBJ_DIR)/emu_ipc.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_serial_sync_and_slb.c $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(TEST_OBJ_DIR)/sdl_console.o $(TEST_OBJ_DIR)/sdl_audio.o $(TEST_OBJ_DIR)/keymap.o $(OBJ_DIR)/serial_host.o $(OBJ_DIR)/emu_ipc.o $(LDFLAGS)

$(BUILD_DIR)/test_vme_bus$(EXE_EXT): $(TEST_DIR)/test_vme_bus.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_vme_bus.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_vme_color$(EXE_EXT): $(TEST_DIR)/test_vme_color.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_vme_color.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_vme_ivpv$(EXE_EXT): $(TEST_DIR)/test_vme_ivpv.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(OBJ_DIR)/pv_rpc_host.o $(OBJ_DIR)/emu_ipc.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_vme_ivpv.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(OBJ_DIR)/pv_rpc_host.o $(OBJ_DIR)/emu_ipc.o $(BASE_LDFLAGS)

$(BUILD_DIR)/test_vme_framethrower$(EXE_EXT): $(TEST_DIR)/test_vme_framethrower.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_vme_framethrower.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_framethrower_asq$(EXE_EXT): $(TEST_DIR)/test_framethrower_asq.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_framethrower_asq.c $(TEST_OBJ_DIR)/vme_bus.o $(TEST_OBJ_DIR)/vme_univision.o $(TEST_OBJ_DIR)/vme_ivpv.o $(TEST_OBJ_DIR)/vme_ivfb.o $(FT_TEST_OBJS) $(TEST_OBJ_DIR)/merlin.o $(TEST_OBJ_DIR)/esdi_dp8466.o $(TEST_OBJ_DIR)/merlin_io_board.o $(TEST_OBJ_DIR)/mem.o $(TEST_OBJ_DIR)/cpu.o $(TEST_OBJ_DIR)/cpu_decode.o $(TEST_OBJ_DIR)/cpu_v3_avx2.o $(TEST_OBJ_DIR)/cpu_arm64_neon.o $(TEST_OBJ_DIR)/cpu_jit_x64_stubs.o $(TEST_OBJ_DIR)/cpu_jit_x64.o $(TEST_ASM_OBJS) $(TEST_OBJ_DIR)/isa_stack.o $(TEST_OBJ_DIR)/isa_arith.o $(TEST_OBJ_DIR)/isa_lisp.o $(TEST_OBJ_DIR)/isa_call.o $(TEST_OBJ_DIR)/isa_sys.o $(TEST_OBJ_DIR)/fpa_w3x64.o $(TEST_OBJ_DIR)/nvram_mk48t02.o $(TEST_OBJ_DIR)/scsi_wd33c93.o $(TEST_OBJ_DIR)/eth_82586.o $(TEST_OBJ_DIR)/console_hw.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_eth$(EXE_EXT): $(TEST_DIR)/test_eth.c $(TEST_OBJ_DIR)/eth_82586.o $(OBJ_DIR)/eth_slirp.o $(OBJ_DIR)/eth_tap_linux.o $(OBJ_DIR)/eth_chaos_udp.o $(OBJ_DIR)/eth_mux.o $(OBJ_DIR)/eth_pcap.o $(OBJ_DIR)/eth_tap_win.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_eth.c $(TEST_OBJ_DIR)/eth_82586.o $(OBJ_DIR)/eth_slirp.o $(OBJ_DIR)/eth_tap_linux.o $(OBJ_DIR)/eth_chaos_udp.o $(OBJ_DIR)/eth_mux.o $(OBJ_DIR)/eth_pcap.o $(OBJ_DIR)/eth_tap_win.o $(DL_LIBS) $(LDFLAGS)

$(BUILD_DIR)/test_console$(EXE_EXT): $(TEST_DIR)/test_console.c $(TEST_OBJ_DIR)/console_hw.o $(TEST_OBJ_DIR)/sdl_console.o $(TEST_OBJ_DIR)/sdl_audio.o $(TEST_OBJ_DIR)/keymap.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_console.c $(TEST_OBJ_DIR)/console_hw.o $(TEST_OBJ_DIR)/sdl_console.o $(TEST_OBJ_DIR)/sdl_audio.o $(TEST_OBJ_DIR)/keymap.o $(LDFLAGS)

$(BUILD_DIR)/test_audio$(EXE_EXT): $(TEST_DIR)/test_audio.c $(OBJ_DIR)/sdl_audio.o $(TEST_OBJ_DIR)/console_hw.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_audio.c $(OBJ_DIR)/sdl_audio.o $(TEST_OBJ_DIR)/console_hw.o $(LDFLAGS)

$(BUILD_DIR)/test_keymap$(EXE_EXT): $(TEST_DIR)/test_keymap.c $(TEST_OBJ_DIR)/keymap.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_keymap.c $(TEST_OBJ_DIR)/keymap.o $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_fep_convert$(EXE_EXT): $(TEST_DIR)/test_fep_convert.c $(SRC_DIR)/fep_convert.c $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CONVERT_CFLAGS) -DFEP_CONVERT_NO_MAIN -o $@ $(TEST_DIR)/test_fep_convert.c $(SRC_DIR)/fep_convert.c

$(BUILD_DIR)/test_debug_ctl$(EXE_EXT): $(TEST_DIR)/test_debug_ctl.c $(OBJ_DIR)/debug_ctl.o $(OBJ_DIR)/bug_report.o $(OBJ_DIR)/pv_rpc_host.o $(OBJ_DIR)/ivory_disasm.o $(OBJ_DIR)/ivory_sym_walk.o $(OBJ_DIR)/emu_ipc.o $(OBJ_DIR)/fep_convert_lib.o $(OBJ_DIR)/serial_host.o $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/sdl_console.o $(OBJ_DIR)/sdl_audio.o $(OBJ_DIR)/keymap.o $(CORE_SO) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_debug_ctl.c $(OBJ_DIR)/debug_ctl.o $(OBJ_DIR)/bug_report.o $(OBJ_DIR)/pv_rpc_host.o $(OBJ_DIR)/ivory_disasm.o $(OBJ_DIR)/ivory_sym_walk.o $(OBJ_DIR)/emu_ipc.o $(OBJ_DIR)/fep_convert_lib.o $(OBJ_DIR)/serial_host.o $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/sdl_console.o $(OBJ_DIR)/sdl_audio.o $(OBJ_DIR)/keymap.o $(DL_LIBS) $(LDFLAGS)

$(BUILD_DIR)/test_snapshot_reload$(EXE_EXT): $(TEST_DIR)/test_snapshot_reload.c $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(CORE_SO) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_snapshot_reload.c $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(DL_LIBS) $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_s7_config$(EXE_EXT): $(TEST_DIR)/test_s7_config.c $(OBJ_DIR)/emu_script.o $(OBJ_DIR)/ft_video_in.o $(VENDOR_OBJ_DIR)/s7.o $(OBJ_DIR)/debug_ctl.o $(OBJ_DIR)/bug_report.o $(OBJ_DIR)/pv_rpc_host.o $(OBJ_DIR)/ivory_disasm.o $(OBJ_DIR)/ivory_sym_walk.o $(OBJ_DIR)/emu_ipc.o $(OBJ_DIR)/fep_convert_lib.o $(OBJ_DIR)/serial_host.o $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/sdl_console.o $(OBJ_DIR)/sdl_audio.o $(OBJ_DIR)/keymap.o $(CORE_SO) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_s7_config.c $(OBJ_DIR)/emu_script.o $(OBJ_DIR)/ft_video_in.o $(VENDOR_OBJ_DIR)/s7.o $(OBJ_DIR)/debug_ctl.o $(OBJ_DIR)/bug_report.o $(OBJ_DIR)/pv_rpc_host.o $(OBJ_DIR)/ivory_disasm.o $(OBJ_DIR)/ivory_sym_walk.o $(OBJ_DIR)/emu_ipc.o $(OBJ_DIR)/fep_convert_lib.o $(OBJ_DIR)/serial_host.o $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/sdl_console.o $(OBJ_DIR)/sdl_audio.o $(OBJ_DIR)/keymap.o $(DL_LIBS) $(LDFLAGS)

$(BUILD_DIR)/test_serial_host$(EXE_EXT): $(TEST_DIR)/test_serial_host.c $(OBJ_DIR)/serial_host.o $(OBJ_DIR)/emu_ipc.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_serial_host.c $(OBJ_DIR)/serial_host.o $(OBJ_DIR)/emu_ipc.o $(BASE_LDFLAGS)

$(BUILD_DIR)/test_ui_workbench$(EXE_EXT): $(TEST_DIR)/test_ui_workbench.c $(UI_OBJS) $(VENDOR_OBJ_DIR)/microui.o $(OBJ_DIR)/emu_script.o $(OBJ_DIR)/ft_video_in.o $(OBJ_DIR)/eth_pcap.o $(OBJ_DIR)/eth_tap_win.o $(VENDOR_OBJ_DIR)/s7.o $(OBJ_DIR)/sdl_console.o $(OBJ_DIR)/sdl_audio.o $(OBJ_DIR)/keymap.o $(TEST_OBJ_DIR)/console_hw.o $(OBJ_DIR)/debug_ctl.o $(OBJ_DIR)/bug_report.o $(OBJ_DIR)/pv_rpc_host.o $(OBJ_DIR)/ivory_disasm.o $(OBJ_DIR)/ivory_sym_walk.o $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/emu_ipc.o $(OBJ_DIR)/fep_convert_lib.o $(OBJ_DIR)/serial_host.o $(CORE_SO) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_ui_workbench.c $(UI_OBJS) $(VENDOR_OBJ_DIR)/microui.o $(OBJ_DIR)/emu_script.o $(OBJ_DIR)/ft_video_in.o $(OBJ_DIR)/eth_pcap.o $(OBJ_DIR)/eth_tap_win.o $(VENDOR_OBJ_DIR)/s7.o $(OBJ_DIR)/sdl_console.o $(OBJ_DIR)/sdl_audio.o $(OBJ_DIR)/keymap.o $(TEST_OBJ_DIR)/console_hw.o $(OBJ_DIR)/debug_ctl.o $(OBJ_DIR)/bug_report.o $(OBJ_DIR)/pv_rpc_host.o $(OBJ_DIR)/ivory_disasm.o $(OBJ_DIR)/ivory_sym_walk.o $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/emu_ipc.o $(OBJ_DIR)/fep_convert_lib.o $(OBJ_DIR)/serial_host.o $(DL_LIBS) $(LDFLAGS)

$(BUILD_DIR)/test_bug_report$(EXE_EXT): $(TEST_DIR)/test_bug_report.c $(OBJ_DIR)/bug_report.o $(OBJ_DIR)/pv_rpc_host.o $(OBJ_DIR)/ivory_disasm.o $(OBJ_DIR)/ivory_sym_walk.o $(OBJ_DIR)/debug_ctl.o $(OBJ_DIR)/emu_ipc.o $(OBJ_DIR)/fep_convert_lib.o $(OBJ_DIR)/serial_host.o $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/sdl_console.o $(OBJ_DIR)/sdl_audio.o $(OBJ_DIR)/keymap.o $(CORE_SO) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_bug_report.c $(OBJ_DIR)/bug_report.o $(OBJ_DIR)/pv_rpc_host.o $(OBJ_DIR)/ivory_disasm.o $(OBJ_DIR)/ivory_sym_walk.o $(OBJ_DIR)/debug_ctl.o $(OBJ_DIR)/emu_ipc.o $(OBJ_DIR)/fep_convert_lib.o $(OBJ_DIR)/serial_host.o $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/sdl_console.o $(OBJ_DIR)/sdl_audio.o $(OBJ_DIR)/keymap.o $(DL_LIBS) $(LDFLAGS)

$(BUILD_DIR)/test_disasm$(EXE_EXT): $(TEST_DIR)/test_disasm.c $(OBJ_DIR)/ivory_disasm.o $(OBJ_DIR)/ivory_sym_walk.o $(OBJ_DIR)/core_loader.o $(CORE_SO) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_disasm.c $(OBJ_DIR)/ivory_disasm.o $(OBJ_DIR)/ivory_sym_walk.o $(OBJ_DIR)/core_loader.o $(DL_LIBS) $(TEST_BASE_LIBS)

$(BUILD_DIR)/test_diff_lockstep$(EXE_EXT): $(TEST_DIR)/test_diff_lockstep.c $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/ivory_disasm.o $(CORE_SO) $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_diff_lockstep.c $(OBJ_DIR)/snapshot.o $(OBJ_DIR)/core_loader.o $(OBJ_DIR)/loader.o $(OBJ_DIR)/ivory_disasm.o $(DL_LIBS) $(BASE_LDFLAGS)

$(BUILD_DIR)/test_video_in$(EXE_EXT): $(TEST_DIR)/test_video_in.c $(OBJ_DIR)/ft_video_in.o $(OBJ_DIR)/emu_ipc.o $(HEADERS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o $@ $(TEST_DIR)/test_video_in.c $(OBJ_DIR)/ft_video_in.o $(OBJ_DIR)/emu_ipc.o $(LDFLAGS)

$(BUILD_DIR) $(OBJ_DIR) $(CORE_OBJ_DIR) $(TEST_OBJ_DIR) $(VENDOR_OBJ_DIR):
	mkdir -p $@

# Exit code 77 = test skipped (user-supplied Boot PROM / media not present).
test: $(TEST_BINS)
	@pass=0; skip=0; for t in $(TEST_BINS); do \
		echo "=== Running $$t ==="; \
		./$$t; rc=$$?; \
		if [ $$rc -eq 77 ]; then skip=$$((skip+1)); echo "--- SKIPPED $$t"; \
		elif [ $$rc -ne 0 ]; then echo "--- FAILED $$t (exit $$rc)"; exit 1; \
		else pass=$$((pass+1)); fi; \
	done; echo "=== Tests: $$pass passed, $$skip skipped ==="

test-e2e: all
	@./$(TEST_DIR)/test_e2e_puppet.sh; rc=$$?; \
	if [ $$rc -eq 77 ]; then echo "--- SKIPPED test-e2e (no Boot PROM)"; exit 0; fi; \
	exit $$rc

dist-win:
	$(MAKE) TARGET_OS=windows all
	@set -eu; \
	OBJDUMP_BIN="$${OBJDUMP:-x86_64-w64-mingw32-objdump}"; \
	DIST_DIR="build-win/dist"; \
	rm -rf "$$DIST_DIR"; \
	mkdir -p "$$DIST_DIR"; \
	cp build-win/ivory-xl1200.exe build-win/libivory_core.dll build-win/ivory-fep-convert.exe xl1200.scm.example "$$DIST_DIR/"; \
	SEARCH_PATH="$${WIN_DLL_SEARCH_PATH:-}"; \
	GCC_DIRS="$$($(CC) -print-search-dirs 2>/dev/null | sed -n 's/^libraries: =//p' || true)"; \
	if [ -n "$$GCC_DIRS" ]; then \
		SEARCH_PATH="$${SEARCH_PATH:+$${SEARCH_PATH}:}$$GCC_DIRS"; \
	fi; \
	is_sys_dll() { \
		case "$$1" in \
			kernel32.dll|user32.dll|ws2_32.dll|advapi32.dll|ucrtbase.dll|msvcrt.dll|gdi32.dll|shell32.dll|ole32.dll|oleaut32.dll|imm32.dll|winmm.dll|setupapi.dll|version.dll|iphlpapi.dll|cfgmgr32.dll|rpcrt4.dll|shlwapi.dll|comdlg32.dll|comctl32.dll|uxtheme.dll|dwmapi.dll|bcrypt.dll|crypt32.dll|secur32.dll|dnsapi.dll|ntdll.dll|avrt.dll|d3d11.dll|dxgi.dll|opengl32.dll|hid.dll|powrprof.dll|shcore.dll|userenv.dll|msimg32.dll|winspool.drv|netapi32.dll|psapi.dll|ksuser.dll|dbghelp.dll|libivory_core.dll|api-ms-win-*.dll|ext-ms-win-*.dll) return 0 ;; \
			*) return 1 ;; \
		esac; \
	}; \
	find_dll() { \
		target="$$1"; \
		OLD_IFS="$$IFS"; IFS=":"; \
		for d in $$SEARCH_PATH; do \
			[ -d "$$d" ] || continue; \
			if [ -f "$$d/$$target" ]; then \
				IFS="$$OLD_IFS"; echo "$$d/$$target"; return 0; \
			fi; \
			cand="$$(find "$$d" -maxdepth 1 -iname "$$target" -type f 2>/dev/null | head -n 1 || true)"; \
			if [ -n "$$cand" ]; then \
				IFS="$$OLD_IFS"; echo "$$cand"; return 0; \
			fi; \
		done; \
		IFS="$$OLD_IFS"; return 1; \
	}; \
	changed=1; \
	missing=0; \
	while [ "$$changed" -eq 1 ]; do \
		changed=0; \
		for bin in "$$DIST_DIR"/*.exe "$$DIST_DIR"/*.dll; do \
			[ -f "$$bin" ] || continue; \
			for dll in $$($$OBJDUMP_BIN -p "$$bin" | tr -d '\r' | awk '/DLL Name:/ { print $$3 }'); do \
				low="$$(printf '%s' "$$dll" | tr '[:upper:]' '[:lower:]')"; \
				if is_sys_dll "$$low"; then continue; fi; \
				if [ -f "$$DIST_DIR/$$dll" ]; then continue; fi; \
				src_dll="$$(find_dll "$$dll" || true)"; \
				if [ -n "$$src_dll" ]; then \
					cp -L "$$src_dll" "$$DIST_DIR/$$dll"; \
					chmod 0644 "$$DIST_DIR/$$dll"; \
					changed=1; \
				else \
					echo "ERROR: unresolved Windows DLL import: $$dll (from $$bin)" >&2; \
					missing=1; \
				fi; \
			done; \
		done; \
	done; \
	if [ "$$missing" -ne 0 ]; then \
		echo "ERROR: dist-win failed due to unresolved non-system Windows DLL imports" >&2; \
		exit 1; \
	fi; \
	echo "Windows dist assembled in $$DIST_DIR:"; \
	ls -la "$$DIST_DIR"

test-win: dist-win
	$(MAKE) TARGET_OS=windows tests-build
	@set -eu; \
	WINE_BIN="$$(command -v wine64 || command -v wine)"; \
	if [ -z "$$WINE_BIN" ]; then echo "ERROR: neither wine64 nor wine found in PATH" >&2; exit 1; fi; \
	WINE_DIR="$$(dirname "$$WINE_BIN")"; \
	WINE_BASE="$$(basename "$$WINE_BIN")"; \
	WINEPREFIX="$$(mktemp -d /tmp/ivory-wine-XXXXXX)"; \
	WINE_DLL_PATH=""; \
	run_wine() { \
		env -i \
			PATH="$$WINE_DIR:/usr/bin:/bin" \
			HOME="$$HOME" \
			TMPDIR="$${TMPDIR:-/tmp}" \
			WINEPREFIX="$$WINEPREFIX" \
			WINEDEBUG=-all \
			SDL_VIDEODRIVER=dummy \
			SDL_AUDIODRIVER=dummy \
			IVORY_FEP_ROM_DIR="$${IVORY_FEP_ROM_DIR:-}" \
			WINEPATH="$$WINE_DLL_PATH" \
			"$$@"; \
	}; \
	trap 'run_wine wineserver -k 2>/dev/null || true; rm -rf "$$WINEPREFIX"' EXIT; \
	run_wine wineboot --init >/dev/null 2>&1; \
	run_wine wineserver -w; \
	run_wine wineserver -p1; \
	DIST_WIN="$$(run_wine winepath -w "$$(pwd)/build-win/dist")"; \
	BUILD_WIN="$$(run_wine winepath -w "$$(pwd)/build-win")"; \
	WINE_DLL_PATH="$$DIST_WIN;$$BUILD_WIN"; \
	pass=0; skip=0; for t in build-win/test_*.exe; do \
		echo "=== [Wine] $$t ==="; \
		rc=0; run_wine "$$WINE_BASE" "$$t" || rc=$$?; \
		if [ $$rc -eq 77 ]; then skip=$$((skip+1)); echo "--- SKIPPED $$t"; \
		elif [ $$rc -ne 0 ]; then echo "--- FAILED $$t (exit $$rc)"; exit 1; \
		else pass=$$((pass+1)); fi; \
	done; echo "=== [Wine] Tests: $$pass passed, $$skip skipped ==="

test-e2e-win: dist-win
	@set -eu; \
	ROM_DIR="$${IVORY_FEP_ROM_DIR:-../ivory-fep-roms/fep330}"; \
	if [ -f "$$ROM_DIR/115988-e.bin" ] && [ -f "$$ROM_DIR/115989-e.bin" ]; then \
		ROM_ARGS="--rom $$ROM_DIR/115988-e.bin --rom-hi $$ROM_DIR/115989-e.bin"; \
	elif [ -f "$$ROM_DIR/rom.dump" ]; then \
		ROM_ARGS="--rom $$ROM_DIR/rom.dump"; \
	else \
		echo "SKIP: test-e2e-win (FEP 3.30 Boot PROM not found in $$ROM_DIR; see README.md)"; \
		exit 0; \
	fi; \
	WINE_BIN="$$(command -v wine64 || command -v wine)"; \
	if [ -z "$$WINE_BIN" ]; then echo "ERROR: neither wine64 nor wine found in PATH" >&2; exit 1; fi; \
	WINE_DIR="$$(dirname "$$WINE_BIN")"; \
	WINE_BASE="$$(basename "$$WINE_BIN")"; \
	WINEPREFIX="$$(mktemp -d /tmp/ivory-wine-e2e-XXXXXX)"; \
	WINE_DLL_PATH=""; \
	run_wine() { \
		env -i \
			PATH="$$WINE_DIR:/usr/bin:/bin" \
			HOME="$$HOME" \
			TMPDIR="$${TMPDIR:-/tmp}" \
			WINEPREFIX="$$WINEPREFIX" \
			WINEDEBUG=-all \
			SDL_VIDEODRIVER=dummy \
			SDL_AUDIODRIVER=dummy \
			IVORY_FEP_ROM_DIR="$${IVORY_FEP_ROM_DIR:-}" \
			WINEPATH="$$WINE_DLL_PATH" \
			"$$@"; \
	}; \
	trap 'run_wine wineserver -k 2>/dev/null || true; rm -rf "$$WINEPREFIX"' EXIT; \
	run_wine wineboot --init >/dev/null 2>&1; \
	run_wine wineserver -w; \
	run_wine wineserver -p1; \
	DIST_WIN="$$(run_wine winepath -w "$$(pwd)/build-win/dist")"; \
	BUILD_WIN="$$(run_wine winepath -w "$$(pwd)/build-win")"; \
	WINE_DLL_PATH="$$DIST_WIN;$$BUILD_WIN"; \
	run_wine "$$WINE_BASE" build-win/ivory-xl1200.exe --headless --no-debug-sock --no-debug-pipe $$ROM_ARGS --script tests/e2e_suite.scm

clean:
	rm -rf build build-win
