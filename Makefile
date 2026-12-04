CC      ?= cc
CFLAGS  := -std=c11 -g -O1 \
           -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror \
           -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
LDFLAGS := -fsanitize=address,undefined

SRC   := src/vr4300.c src/n64sys.c src/rsp.c src/rdp.c src/vi.c src/pif.c src/save.c src/stretch.c
TESTS := tests/test_main.c tests/test_alu.c tests/test_branch.c tests/test_ldst.c tests/test_system.c tests/test_cop0.c tests/test_fpu.c tests/test_n64sys.c tests/test_rsp.c tests/test_rdp.c tests/test_vi.c tests/test_stretch.c tests/test_frontend.c tools/frontend.c

.PHONY: test clean romtest systemtest test-threads test-tsan test-scalar test-bounds
test: build/tests
	./build/tests

# The same tests with RDP primitives drawn on 4 threads (rdp_set_threads),
# and under ThreadSanitizer
test-threads: build/tests-threads
	./build/tests-threads
build/tests-threads: build/tests
	$(CC) $(CFLAGS) -DRDP_TEST_THREADS=4 $(SRC) $(TESTS) $(LDFLAGS) -o $@
# The same tests with every RDP RDRAM access checked against its command's
# bound (rdp_set_async's exactness); fails on any access outside it
test-bounds: build/tests-bounds
	./build/tests-bounds
build/tests-bounds: build/tests
	$(CC) $(CFLAGS) -DRDP_TEST_BOUNDS $(SRC) $(TESTS) $(LDFLAGS) -o $@
# The same tests with the portable RSP multiply code (no NEON)
test-scalar: build/tests-scalar
	./build/tests-scalar
build/tests-scalar: build/tests
	$(CC) $(CFLAGS) -DRSP_NO_SIMD $(SRC) $(TESTS) $(LDFLAGS) -o $@
test-tsan: build/tests-tsan
	./build/tests-tsan
build/tests-tsan: build/tests
	$(CC) $(subst address$(comma)undefined,thread,$(CFLAGS)) -DRDP_TEST_THREADS=4 $(SRC) $(TESTS) -fsanitize=thread -o $@
comma := ,

build/tests: $(SRC) $(TESTS) tools/frontend.h src/vr4300.h src/n64sys.h src/rsp.h src/rdp.h src/vi.h src/pif.h src/save.h src/stretch.h tests/test.h tests/testmem.h tests/rsp_vu_hw_tables.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRC) $(TESTS) $(LDFLAGS) -o $@

# Community test ROMs (not in the repo): make romtest ROMS="path/*.z64"
romtest: build/romtest
	./build/romtest $(ROMS)

build/romtest: $(SRC) tools/romtest.c src/vr4300.h src/n64sys.h src/rsp.h src/rdp.h src/pif.h src/save.h src/stretch.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRC) tools/romtest.c $(LDFLAGS) -o $@

# nemu64-test (not in the repo): make systemtest ROM=path/n64-systemtest.z64
systemtest: build/systemtest
	./build/systemtest $(ROM)

build/systemtest: $(SRC) tools/systemtest.c src/vr4300.h src/n64sys.h src/rsp.h src/rdp.h src/pif.h src/save.h src/stretch.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(SRC) tools/systemtest.c $(LDFLAGS) -o $@

clean:
	rm -rf build

# Front end (SDL3 from Homebrew), release build: make n64run; ./build/n64run rom.z64
SDL_PREFIX ?= /opt/homebrew
RELFLAGS := -std=c11 -O2 -flto -DNDEBUG -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror
.PHONY: n64run
n64run: build/n64run

build/n64run: $(SRC) tools/n64run.c tools/frontend.c tools/frontend.h tools/ui.c tools/ui.h src/vr4300.h src/n64sys.h src/rsp.h src/rdp.h src/vi.h src/pif.h src/save.h src/stretch.h
	@mkdir -p build
	$(CC) $(RELFLAGS) -isystem $(SDL_PREFIX)/include $(SRC) tools/frontend.c tools/ui.c tools/n64run.c -L$(SDL_PREFIX)/lib -lSDL3 -Wl,-rpath,$(SDL_PREFIX)/lib -o $@
