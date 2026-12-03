CC      ?= cc
CFLAGS  := -std=c11 -g -O1 \
           -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror \
           -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
LDFLAGS := -fsanitize=address,undefined

SRC   := src/vr4300.c
TESTS := tests/test_main.c tests/test_alu.c tests/test_branch.c tests/test_ldst.c tests/test_system.c tests/test_cop0.c tests/test_fpu.c

.PHONY: test clean
test: build/tests
	./build/tests

build/tests: $(SRC) $(TESTS) src/vr4300.h tests/test.h tests/testmem.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRC) $(TESTS) $(LDFLAGS) -o $@

clean:
	rm -rf build
