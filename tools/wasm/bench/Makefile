# The benchmark on this computer: make run (fast-interp), make run WAMR_MODE=classic, make run WAMR_METER=0 (no budget).
# The board's: idf/ (README in design/os/installable-apps.md).
WAMR_DIR := $(abspath ../../../components/wamr)
include $(WAMR_DIR)/wamr.mk
B := build/$(WAMR_MODE)$(if $(filter 0,$(WAMR_METER)),-nometer)
OBJS = $(patsubst $(WAMR_DIR)/%,$(B)/w/%.o,$(WAMR_SRCS) $(WAMR_INVOKE))
$(B)/bench: $(OBJS) bench.c bench_app.c host_main.c
	clang -O2 -I$(WAMR_CORE)/iwasm/include $(WAMR_DEFS) -o $@ $(OBJS) bench.c host_main.c -x c -DFIG_APP_NATIVE bench_app.c -lpthread -lm
$(B)/w/%.o: $(WAMR_DIR)/%
	@mkdir -p $(@D)
	clang $(WAMR_CFLAGS) -c $< -o $@
bench.wasm: bench_app.c ../figos_app.h
	../build.sh bench_app.c bench.wasm
run: $(B)/bench bench.wasm
	$(B)/bench bench.wasm $(WAMR_MODE)
.PHONY: run
