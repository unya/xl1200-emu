# SPDX-License-Identifier: MIT
# Makefile for tools/gns/ — Portable Common Lisp Genera Network Server Framework

SBCL ?= sbcl
REPO_ROOT := $(abspath ../..)
VENDOR_LISP := $(REPO_ROOT)/vendor/lisp

USOCKET_DIR := $(VENDOR_LISP)/usocket
BT_DIR := $(VENDOR_LISP)/bordeaux-threads
SPLIT_SEQ_DIR := $(VENDOR_LISP)/split-sequence
ALEXANDRIA_DIR := $(VENDOR_LISP)/alexandria
TRIVIAL_FEATURES_DIR := $(VENDOR_LISP)/trivial-features
GLOBAL_VARS_DIR := $(VENDOR_LISP)/global-vars
BABEL_DIR := $(VENDOR_LISP)/babel
TRIVIAL_GARBAGE_DIR := $(VENDOR_LISP)/trivial-garbage

ASDF_INIT = (asdf:initialize-source-registry '(:source-registry (:tree \"$(VENDOR_LISP)/\") (:tree \"$(CURDIR)/\") :inherit-configuration))

.PHONY: deps compile-core test test-cli run-example clean

deps:
	@mkdir -p "$(VENDOR_LISP)"
	@if [ ! -d "$(USOCKET_DIR)/.git" ]; then \
		git clone --depth 1 https://github.com/usocket/usocket.git "$(USOCKET_DIR)"; \
	else \
		git -C "$(USOCKET_DIR)" pull --ff-only; \
	fi
	@if [ ! -d "$(BT_DIR)/.git" ]; then \
		git clone --depth 1 https://github.com/sionescu/bordeaux-threads.git "$(BT_DIR)"; \
	else \
		git -C "$(BT_DIR)" pull --ff-only; \
	fi
	@if [ ! -d "$(SPLIT_SEQ_DIR)/.git" ]; then \
		git clone --depth 1 https://github.com/sharplispers/split-sequence.git "$(SPLIT_SEQ_DIR)"; \
	else \
		git -C "$(SPLIT_SEQ_DIR)" pull --ff-only; \
	fi
	@if [ ! -d "$(ALEXANDRIA_DIR)/.git" ]; then \
		git clone --depth 1 https://gitlab.common-lisp.net/alexandria/alexandria.git "$(ALEXANDRIA_DIR)"; \
	else \
		git -C "$(ALEXANDRIA_DIR)" pull --ff-only; \
	fi
	@if [ ! -d "$(TRIVIAL_FEATURES_DIR)/.git" ]; then \
		git clone --depth 1 https://github.com/trivial-features/trivial-features.git "$(TRIVIAL_FEATURES_DIR)"; \
	else \
		git -C "$(TRIVIAL_FEATURES_DIR)" pull --ff-only; \
	fi
	@if [ ! -d "$(GLOBAL_VARS_DIR)/.git" ]; then \
		git clone --depth 1 https://github.com/lmj/global-vars.git "$(GLOBAL_VARS_DIR)"; \
	else \
		git -C "$(GLOBAL_VARS_DIR)" pull --ff-only; \
	fi
	@if [ ! -d "$(BABEL_DIR)/.git" ]; then \
		git clone --depth 1 https://github.com/cl-babel/babel.git "$(BABEL_DIR)"; \
	else \
		git -C "$(BABEL_DIR)" pull --ff-only; \
	fi
	@if [ ! -d "$(TRIVIAL_GARBAGE_DIR)/.git" ]; then \
		git clone --depth 1 https://github.com/trivial-garbage/trivial-garbage.git "$(TRIVIAL_GARBAGE_DIR)"; \
	else \
		git -C "$(TRIVIAL_GARBAGE_DIR)" pull --ff-only; \
	fi

compile-core:
	@echo "=== [SBCL] Loading :gns/core ==="
	$(SBCL) --noinform --non-interactive \
		--eval "(require :asdf)" \
		--eval "$(ASDF_INIT)" \
		--eval "(asdf:load-system :gns/core)"

test:
	@echo "=== [SBCL] Running GNS unit & loopback integration tests ==="
	$(SBCL) --noinform --non-interactive \
		--eval "(require :asdf)" \
		--eval "$(ASDF_INIT)" \
		--eval "(asdf:load-system :gns)" \
		--load tests/run-tests.lisp

test-cli:
	@echo "=== [SBCL] Testing GNS CLI --help ==="
	./bin/gns --help

run-example:
	./bin/gns --site examples/local-site.lisp --verbose $(ARGS)
