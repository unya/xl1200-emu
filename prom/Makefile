# SPDX-License-Identifier: MIT
# Makefile for Clean-Room XL1200 SCSI/CD-ROM Boot PROM & Custom IFEP 328 Overlays

IVASM ?= ../tools/ivasm/bin/ivasm
BUILD_DIR := build

PROM_SRC := src/boot-prom.lisp
PROM_DUMP := $(BUILD_DIR)/custom-rom.dump
PROM_LO := $(BUILD_DIR)/115988-custom.bin
PROM_HI := $(BUILD_DIR)/115989-custom.bin

OVERLAY_SRC := overlays/hello-overlay.lisp
OVERLAY_OUT := $(BUILD_DIR)/custom-diag.flod

DIAG_SRC := diag/diag-prom.lisp
DIAG_OUT := ../emu/tests/fixtures/diag-prom.dump

.PHONY: all prom overlay diag check-diag inspect clean

all: prom overlay diag

prom: $(PROM_DUMP)

$(PROM_DUMP): $(PROM_SRC) $(wildcard src/*.lisp) | $(BUILD_DIR)
	$(IVASM) asm $(PROM_SRC) -o $(PROM_DUMP) --split-lo $(PROM_LO) --split-hi $(PROM_HI)
	@SZ=$$(wc -c < "$(PROM_DUMP)"); \
	if [ "$$SZ" -gt 59000 ]; then \
		echo "ERROR: $(PROM_DUMP) ($$SZ B) approaches scratch RAM at 0xF800A000 (max 59000 B)" >&2; \
		exit 1; \
	fi

overlay: $(OVERLAY_OUT)

$(OVERLAY_OUT): $(OVERLAY_SRC) $(wildcard overlays/*.lisp) | $(BUILD_DIR)
	$(IVASM) asm $(OVERLAY_SRC) -o $(OVERLAY_OUT)

diag: $(DIAG_OUT)

$(DIAG_OUT): $(DIAG_SRC) $(wildcard diag/*.lisp)
	mkdir -p $(dir $(DIAG_OUT))
	$(IVASM) asm $(DIAG_SRC) -o $(DIAG_OUT)

check-diag: | $(BUILD_DIR)
	$(IVASM) asm $(DIAG_SRC) -o $(BUILD_DIR)/diag-prom.check.dump
	cmp -s $(BUILD_DIR)/diag-prom.check.dump $(DIAG_OUT)
	rm -f $(BUILD_DIR)/diag-prom.check.dump
	@echo "OK: $(DIAG_OUT) matches $(DIAG_SRC) byte-for-byte"

$(BUILD_DIR):
	mkdir -p $@

inspect: all
	$(IVASM) inspect $(PROM_DUMP)
	$(IVASM) inspect $(OVERLAY_OUT)

clean:
	rm -rf $(BUILD_DIR)
