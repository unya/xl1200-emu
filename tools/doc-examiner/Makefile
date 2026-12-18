# SPDX-License-Identifier: MIT
# Makefile for tools/doc-examiner/ — McCLIM Symbolics Document Examiner Viewer

SBCL ?= sbcl
XVFB ?= Xvfb
USE_XVFB ?= 1
REPO_ROOT := $(abspath ../..)
MCCLIM_DIR := $(REPO_ROOT)/vendor/lisp/mcclim

.PHONY: deps test test-smoke run

deps:
	@if [ ! -d "$(MCCLIM_DIR)/.git" ]; then \
		mkdir -p "$(REPO_ROOT)/vendor/lisp"; \
		git clone --depth 1 https://codeberg.org/McCLIM/McCLIM.git "$(MCCLIM_DIR)"; \
	else \
		git -C "$(MCCLIM_DIR)" pull --ff-only; \
	fi

test:
	@echo "=== [SBCL] Running doc-examiner unit & style tests ==="
	$(SBCL) --noinform --non-interactive \
		--eval '(load "~/quicklisp/setup.lisp")' \
		--eval "(asdf:initialize-source-registry '(:source-registry (:tree \"$(MCCLIM_DIR)/\") (:tree \"$(REPO_ROOT)/tools/doc-convert/\") (:tree \"$(CURDIR)/\") :inherit-configuration))" \
		--eval '(ql:quickload :ivory-doc-examiner :silent t)' \
		--load tests/suite.lisp

test-smoke:
	@echo "=== [Live McCLIM Window Smoke Test (BOW -> WOB -> TOC -> Overview -> Quit)] ==="
	@set -e; \
	XVFB_PID=""; DISP_FILE=""; \
	cleanup() { \
		if [ -n "$$XVFB_PID" ]; then kill "$$XVFB_PID" 2>/dev/null || true; wait "$$XVFB_PID" 2>/dev/null || true; fi; \
		if [ -n "$$DISP_FILE" ]; then rm -f "$$DISP_FILE"; fi; \
	}; \
	trap cleanup EXIT INT TERM; \
	if [ "$(USE_XVFB)" = "1" ] && command -v "$(XVFB)" >/dev/null 2>&1; then \
		DISP_FILE=$$(mktemp); \
		"$(XVFB)" -displayfd 3 -screen 0 1280x900x24 -nolisten tcp 3>"$$DISP_FILE" 2>/dev/null & \
		XVFB_PID=$$!; \
		for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do \
			[ -s "$$DISP_FILE" ] && break; \
			sleep 0.1; \
		done; \
		DISP_NUM=$$(tr -d '\r\n' < "$$DISP_FILE"); \
		if [ -z "$$DISP_NUM" ]; then echo "ERROR: Xvfb failed to start" >&2; exit 1; fi; \
		export DISPLAY=":$$DISP_NUM"; \
		unset WAYLAND_DISPLAY; \
		echo "Running smoke test on isolated Xvfb DISPLAY=$$DISPLAY"; \
	fi; \
	$(SBCL) --noinform --non-interactive \
		--eval '(load "~/quicklisp/setup.lisp")' \
		--eval "(asdf:initialize-source-registry '(:source-registry (:tree \"$(MCCLIM_DIR)/\") (:tree \"$(REPO_ROOT)/tools/doc-convert/\") (:tree \"$(CURDIR)/\") :inherit-configuration))" \
		--eval '(ql:quickload :ivory-doc-examiner :silent t)' \
		--load tests/test-live-smoke.lisp

run:
	./bin/ivory-doc-examiner $(ARGS)
