# SPDX-License-Identifier: MIT
# Top-level Makefile for the Symbolics Ivory XL1200 Emulator repository.

.DEFAULT_GOAL := help

NIX       ?= nix
JOBS      ?= $(shell nproc 2>/dev/null || echo 4)
SITE_DIR  ?= _site
HUGO_BIND ?= 127.0.0.1
HUGO_PORT ?= 1313
AGAINST   ?=

# Automatically enter `nix develop` when nix is installed and not already in a devShell.
USE_NIX ?= $(if $(IN_NIX_SHELL),0,$(if $(shell command -v $(NIX) 2>/dev/null),1,0))
ifeq ($(USE_NIX),1)
RUN     := $(NIX) develop --command
SUBMAKE := $(NIX) develop --command make
else
RUN     :=
SUBMAKE := $(MAKE)
endif

SITE_OUT := $(abspath $(SITE_DIR))

.PHONY: help all dist-all release-all \
        emu prom site site-serve serve dev \
        linux windows linux-bundle \
        test test-emu test-e2e test-win test-ivasm check-human-prose \
        clean

help:
	@printf '%s\n' \
		'Ivory XL1200 Emulator — Top-Level Build & Dev Targets' \
		'' \
		'Local Builds:' \
		'  make all               Build local emulator, open-source Boot PROM, and Hugo site' \
		'  make emu               Build C11 emulator (ivory-xl1200, libivory_core.so, ivory-fep-convert)' \
		'  make prom              Assemble open-source XL1200 Boot PROM & diagnostic overlay' \
		'  make site              Build minified Hugo static website into $(SITE_DIR)/' \
		'' \
		'Website Dev Server:' \
		'  make site-serve        Start Hugo live-reload dev server at http://$(HUGO_BIND):$(HUGO_PORT)/' \
		'  make serve | make dev  Aliases for site-serve' \
		'' \
		'Distribution & Cross-Platform Builds (via scripts/build.sh / Nix):' \
		'  make linux             Build & stage Linux x86_64 binaries into dist/linux-x86_64/' \
		'  make windows           Cross-compile Windows x86_64 binaries + DLLs + .zip via .#mingw' \
		'  make linux-bundle      Build self-contained Linux .tar.gz + .run via Nix .#linux-bundle' \
		'  make dist-all          Build all distribution artifacts (linux, windows, linux-bundle, site, prom)' \
		'' \
		'Tests & Checks:' \
		'  make test              Run emulator unit tests, ivasm SBCL tests, and human-prose lint' \
		'  make test-emu          Run C11 emulator unit tests' \
		'  make test-e2e          Run C11 emulator puppet E2E suite (skips without ROM)' \
		'  make test-win          Cross-compile Windows target and run Wine unit test suite' \
		'  make test-ivasm        Run multi-CL (SBCL/ECL/CLISP) ivasm test suite' \
		'  make check-human-prose Lint human-prose blocks (set AGAINST=master for diff immutability check)' \
		'' \
		'Housekeeping:' \
		'  make clean             Remove emu/, prom/, $(SITE_DIR)/, and dist/ build outputs' \
		'' \
		'Variables: JOBS=$(JOBS) HUGO_BIND=$(HUGO_BIND) HUGO_PORT=$(HUGO_PORT) SITE_DIR=$(SITE_DIR) USE_NIX=$(USE_NIX)'

all: emu prom site

emu:
	$(SUBMAKE) -C emu -j$(JOBS) all

prom:
	$(SUBMAKE) -C prom all

site:
	rm -rf "$(SITE_OUT)"
	$(RUN) hugo --noBuildLock --source "$(CURDIR)/site" --destination "$(SITE_OUT)" --minify

site-serve:
	$(RUN) hugo server --noBuildLock --renderToMemory --source "$(CURDIR)/site" --bind "$(HUGO_BIND)" --port "$(HUGO_PORT)"

serve: site-serve
dev: site-serve

linux:
	./scripts/build.sh linux

windows:
	./scripts/build.sh windows

linux-bundle:
	./scripts/build.sh linux-bundle

dist-all: prom
	./scripts/build.sh all

release-all: dist-all

test: test-emu check-human-prose
	$(SUBMAKE) -C tools/ivasm test-sbcl

test-emu:
	$(SUBMAKE) -C emu test

test-e2e:
	$(SUBMAKE) -C emu test-e2e

test-win:
	$(NIX) develop .#mingw --command make -C emu TARGET_OS=windows -j$(JOBS) all dist-win test-win

test-ivasm:
	$(SUBMAKE) -C tools/ivasm test-all

check-human-prose:
	@if [ -n "$(AGAINST)" ]; then \
		./scripts/check-human-prose.sh --against "$(AGAINST)"; \
	else \
		./scripts/check-human-prose.sh; \
	fi

clean:
	$(MAKE) -C emu clean
	$(MAKE) -C prom clean
	rm -rf "$(SITE_OUT)" "$(CURDIR)/dist"
