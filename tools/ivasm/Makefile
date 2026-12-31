# SPDX-License-Identifier: MIT
# Makefile for tools/ivasm/ — Multi-CL Portability & Golden C<->CL Test Suite

SBCL ?= sbcl
ECL ?= ecl
CLISP ?= clisp

.PHONY: test test-sbcl test-ecl test-clisp test-cli test-all test-golden-c test-real-media test-ibin-corpus test-vbin-corpus

test: test-sbcl test-cli test-golden-c

test-sbcl:
	@echo "=== [SBCL] Running ivasm test suite ==="
	$(SBCL) --noinform --non-interactive \
		--eval '(handler-bind ((warning (lambda (w) (format *error-output* "SBCL WARNING: ~A~%" w)))) (load "src/load.lisp"))' \
		--load tests/suite.lisp

test-ecl:
	@echo "=== [ECL] Running ivasm test suite ==="
	$(ECL) --norc -load src/load.lisp -load tests/suite.lisp

test-clisp:
	@echo "=== [CLISP] Running ivasm test suite ==="
	$(CLISP) -norc -q -i src/load.lisp tests/suite.lisp

test-cli:
	@bash tests/test-cli.sh

test-golden-c:
	@echo "=== [C <-> CL Golden Cross-Check] ==="
	@if [ ! -x ../../emu/build/test_disasm ]; then \
		echo "SKIP: ../../emu/build/test_disasm not built (run make -C emu tests-build)"; \
		exit 0; \
	fi
	../../emu/build/test_disasm --emit-golden /tmp/ivasm_golden_c.lisp
	IVASM_GOLDEN_FILE=/tmp/ivasm_golden_c.lisp $(SBCL) --noinform --non-interactive \
		--load src/load.lisp --load tests/test-golden-c.lisp
	rm -f /tmp/ivasm_golden_c.lisp

test-real-media:
	@echo "=== [Authentic Local Media Round-Trip Gate] ==="
	$(SBCL) --noinform --non-interactive \
		--load src/load.lisp --load tests/test-real-media.lisp

test-ibin-corpus:
	@echo "=== [Full Authentic .IBIN Corpus 0-Diff Round-Trip Gate] ==="
	$(SBCL) --noinform --non-interactive \
		--load src/load.lisp --load tests/test-ibin-corpus.lisp

test-vbin-corpus:
	@echo "=== [Full Authentic OpenGenera .VBIN Corpus 0-Diff Round-Trip Gate] ==="
	$(SBCL) --noinform --non-interactive \
		--load src/load.lisp --load tests/test-vbin-corpus.lisp

test-all: test-sbcl test-ecl test-clisp test-cli test-golden-c test-real-media test-ibin-corpus test-vbin-corpus
