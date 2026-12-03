# FloatFlux - POSIX build (macOS / Linux). Windows: use CMake or the VS solution.
CC      ?= cc
CFLAGS  ?= -O3
CFLAGS  += -std=gnu99 -Wall -Wextra
LDLIBS  += -lpthread

CORE = core/ffx_codec.c core/ffx_codec_avx2.c core/ffx_format.c core/ffx_md5.c
HDRS = core/ffx.h core/ffx_internal.h core/ffx_tables.h

all: ffx

ffx: cli/ffx_cli.c cli/ffx_threads.h $(CORE) $(HDRS)
	$(CC) $(CFLAGS) -o $@ cli/ffx_cli.c $(CORE) $(LDLIBS)

tests/seek_test: tests/seek_test.c $(CORE) $(HDRS)
	$(CC) $(CFLAGS) -o $@ tests/seek_test.c $(CORE)

test: ffx tests/seek_test
	python3 tests/run_tests.py ./ffx "" ./tests/seek_test

clean:
	rm -f ffx tests/seek_test

.PHONY: all test clean
