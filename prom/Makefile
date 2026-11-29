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

.PHONY: all prom overlay inspect clean

all: prom overlay

prom: $(PROM_DUMP)

$(PROM_DUMP): $(PROM_SRC) $(wildcard src/*.lisp) | $(BUILD_DIR)
	$(IVASM) asm $(PROM_SRC) -o $(PROM_DUMP) --split-lo $(PROM_LO) --split-hi $(PROM_HI)

overlay: $(OVERLAY_OUT)

$(OVERLAY_OUT): $(OVERLAY_SRC) $(wildcard overlays/*.lisp) | $(BUILD_DIR)
	$(IVASM) asm $(OVERLAY_SRC) -o $(OVERLAY_OUT)

$(BUILD_DIR):
	mkdir -p $@

inspect: all
	$(IVASM) inspect $(PROM_DUMP)
	$(IVASM) inspect $(OVERLAY_OUT)

clean:
	rm -rf $(BUILD_DIR)
