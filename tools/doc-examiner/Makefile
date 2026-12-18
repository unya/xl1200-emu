# SPDX-License-Identifier: MIT
# Makefile for tools/doc-examiner/ — McCLIM Symbolics Document Examiner Viewer

SBCL ?= sbcl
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
	@echo "=== [Live McCLIM Window Smoke Test (BOW -> WOB -> Overview -> Quit)] ==="
	$(SBCL) --noinform --non-interactive \
		--eval '(load "~/quicklisp/setup.lisp")' \
		--eval "(asdf:initialize-source-registry '(:source-registry (:tree \"$(MCCLIM_DIR)/\") (:tree \"$(REPO_ROOT)/tools/doc-convert/\") (:tree \"$(CURDIR)/\") :inherit-configuration))" \
		--eval '(ql:quickload :ivory-doc-examiner :silent t)' \
		--load tests/test-live-smoke.lisp

run:
	./bin/ivory-doc-examiner $(ARGS)
