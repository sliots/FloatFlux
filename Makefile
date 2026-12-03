# FloatFlux - POSIX build (macOS / Linux). Windows: use CMake or the VS solution.
CC      ?= cc
CFLAGS  ?= -O3
CFLAGS  += -std=gnu99 -Wall -Wextra
LDLIBS  += -lpthread

CORE = core/ffx_codec.c core/ffx_codec_avx2.c core/ffx_format.c core/ffx_md5.c core/ffx_tags.c core/ffx_file.c
HDRS = core/ffx.h core/ffx_internal.h core/ffx_tables.h

ifeq ($(shell uname -s),Darwin)
SHLIB   = libfloatflux.dylib
SHFLAGS = -dynamiclib -install_name @rpath/$(SHLIB)
else
SHLIB   = libfloatflux.so
SHFLAGS = -shared -Wl,-soname,$(SHLIB)
endif

all: ffx

ffx: cli/ffx_cli.c cli/ffx_threads.h cli/ffx_input.h cli/ffx_loudness.h $(CORE) $(HDRS)
	$(CC) $(CFLAGS) -o $@ cli/ffx_cli.c $(CORE) $(LDLIBS) -lm

# shared library exporting the API in core/ffx.h
lib: $(SHLIB)
$(SHLIB): $(CORE) $(HDRS)
	$(CC) $(CFLAGS) -fPIC -fvisibility=hidden -DFFX_BUILDING $(SHFLAGS) -o $@ $(CORE)

tests/seek_test: tests/seek_test.c $(CORE) $(HDRS)
	$(CC) $(CFLAGS) -o $@ tests/seek_test.c $(CORE)

tests/api_test: tests/api_test.c $(CORE) $(HDRS)
	$(CC) $(CFLAGS) -o $@ tests/api_test.c $(CORE) -lm

test: ffx tests/seek_test tests/api_test
	python3 tests/run_tests.py ./ffx "" ./tests/seek_test ./tests/api_test

clean:
	rm -f ffx tests/seek_test tests/api_test libfloatflux.so libfloatflux.dylib

.PHONY: all lib test clean
