# figOS Link's C tests and tools, on the Mac, Linux or Windows (MSYS2 clang64) (link/README.md):
#   make test     the Noise vectors, Link's own vectors, the malformed-input fuzz, the durable store under power cuts
#   make figlink  the fake device behind `figos link test`
# Windows: the programs are .exe, with the host harness's few POSIX names (tools/host/src/win_compat.h). WIN comes from
# tools/host/Makefile when it runs this one (it has set OS to its components folder by then), or from make's OS here.
ifndef WIN
WIN := $(filter Windows_NT,$(OS))
endif
EXE := $(if $(WIN),.exe,)
FIGOS := $(abspath $(CURDIR)/../..)
LINK = $(FIGOS)/components/figos/link
MONO = $(FIGOS)/components/figos/third_party/monocypher
CJSON = $(FIGOS)/tools/host/third_party/cJSON
B ?= build
CC = clang
SAN = -fsanitize=address,undefined -fno-sanitize-recover=all
WIN_CFLAGS =
WIN_LIBS =
ifneq ($(WIN),)
WIN_CFLAGS = -D_POSIX_THREAD_SAFE_FUNCTIONS -include $(FIGOS)/tools/host/src/win_compat.h
WIN_LIBS = -lws2_32
endif
CFLAGS = -std=gnu11 -O1 -g $(SAN) -DLK_TESTING $(WIN_CFLAGS) -Wall -Wno-deprecated-declarations -Wno-unused-function -I$(LINK) -I$(MONO) -I$(CJSON) -I$(CURDIR)
CORE = $(LINK)/noise.c $(LINK)/lk_crypto.c $(LINK)/lk_proto.c $(LINK)/lk_store.c $(LINK)/lk_queue.c $(MONO)/monocypher.c $(CJSON)/cJSON.c
HDRS = $(wildcard $(LINK)/*.h) $(CURDIR)/tl_util.h
PROGS = test_noise test_link fuzz_link test_store test_queue

all: $(addprefix $(B)/,$(addsuffix $(EXE),$(PROGS))) $(B)/figlink$(EXE)

$(B)/%$(EXE): %.c $(CORE) $(HDRS) | $(B)
	$(CC) $(CFLAGS) -o $@ $< $(CORE) $(WIN_LIBS)
$(B):
	mkdir -p $@

test: $(addprefix $(B)/,$(addsuffix $(EXE),$(PROGS)))
	$(B)/test_noise $(FIGOS)/link/vectors/noise/cacophony.json
	$(B)/test_link $(FIGOS)/link/vectors
	$(B)/fuzz_link 20000
	$(B)/test_store 1000
	$(B)/test_queue

clean:
	rm -rf $(B)
.PHONY: all test clean
