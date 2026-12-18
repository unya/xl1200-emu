# SPDX-License-Identifier: MIT
# Makefile for tools/doc-convert/ — Multi-CL Portability, CLI, and Real .SAB Corpus Suite

SBCL ?= sbcl
ECL ?= ecl
CLISP ?= clisp

.PHONY: test test-sbcl test-ecl test-clisp test-cli test-corpus test-all

test: test-sbcl test-cli

test-sbcl:
	@echo "=== [SBCL] Running doc-convert unit test suite ==="
	$(SBCL) --noinform --non-interactive \
		--eval '(handler-bind ((warning (lambda (w) (format *error-output* "SBCL WARNING: ~A~%" w)))) (load "src/load.lisp"))' \
		--load tests/suite.lisp

test-ecl:
	@echo "=== [ECL] Running doc-convert unit test suite ==="
	$(ECL) --norc -load src/load.lisp -load tests/suite.lisp

test-clisp:
	@echo "=== [CLISP] Running doc-convert unit test suite ==="
	$(CLISP) -norc -q -i src/load.lisp tests/suite.lisp

test-cli:
	@bash tests/test-cli.sh

test-corpus:
	@echo "=== [Authentic .SAB Corpus & Searchable PDF Gate] ==="
	$(SBCL) --noinform --non-interactive \
		--load src/load.lisp --load tests/test-corpus.lisp

test-all: test-sbcl test-ecl test-clisp test-cli test-corpus
