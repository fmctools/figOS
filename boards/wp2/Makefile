# libfigos.a: figOS built for the CMF Watch Pro 2 with this folder's board layer. The firmware around it (the stub in
# the stock app.bin, and the Rust image entry with the stock bridge, wp2.h) is firmware/ here (firmware/README.md).
# figOS is compiled as its host simulator compiles it (HOST=1: no ESP-IDF; tools/host/Makefile is the reference for
# the source list and flags); the platform layer plays what the simulator's tools/host/src plays, on the watch.
#   make -C boards/wp2 OUT=<dir>     (firmware/shell/build.rs runs it)
FIGOS := $(abspath $(CURDIR)/../..)
OS := $(FIGOS)/components/figos
OUT ?= $(CURDIR)/build
CC = arm-none-eabi-gcc
AR = arm-none-eabi-ar
# Cortex-M33 with its single-precision FPU; soft-float calling convention, as the Rust side (thumbv7em-none-eabi)
ARCH = -mcpu=cortex-m33 -mthumb -mfloat-abi=softfp -mfpu=fpv5-sp-d16 -mword-relocations
export ARCH
# no movw/movt for addresses: the app image takes R_ARM_ABS32 relocations only (-mword-relocations), checked by
# wp2apps pack
CFLAGS = $(ARCH) -std=gnu11 -O2 -g -ffunction-sections -fdata-sections -fno-common -DHOST=1 -Dtime=host_time \
         -I$(CURDIR) -I$(FIGOS)/tools/host/stubs -I$(FIGOS)/tools/host/third_party/cJSON \
         -I$(OS)/include -I$(OS)/core -I$(OS)/ui -I$(OS)/sys -I$(OS)/link -I$(OS) $(addprefix -I,$(APP_DIRS)) \
         -Wall -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-missing-braces
# FIGOS_LOG=1 firmware/build: figOS's info log too (boards/wp2/rtos.c host_log); ponytail: only rtos.c reads it, so
# touch rtos.c when switching. -O2, not -Os: frames ~10 % faster in the emulator for 80 KB more image
CFLAGS += $(if $(FIGOS_LOG),-DWP2_LOG_INFO)
# the frame loop's rate (sys/os.c; without it 30 a second, the simulator's): the stock composer posts back-pressure it
# (board.c board_lcd_frame waits for the last post), and a still screen still sleeps (host_pace).
# 30, as before 2026-12-20. Tried on the watch that day: a bare 60 (a frame took longer than its period, figOS kept the
# CPU while an app animated: apps lagged, resets more often) and 60 with 30 % of every pass left to the stock
# (touch and the UI less smooth than at 30). The panel is the limit anyway: the stock composer takes ~33 ms to show a
# frame of ~180k px (console fps, @SEND), so 30 is what it can show (but a moving list's and a transition's frames,
# which go past it: docs/wp2-display-engine.md). Measure (console fps, FIGOS_LOG=1) before
# changing it again. Small frames run at twice this (sys/os.c fig__frame_period: under 8 ms of figOS's thread and the
# display done with the frame inside 15 ms, two in a row); console fps counts them ("loops at 60 Hz"). Not yet
# measured on the watch: if its composer takes a small frame no faster than a whole one, nothing changes
FRAME_HZ ?= 30
CFLAGS += -DFIG_FRAME_HZ=$(FRAME_HZ)
# the LCDC cuts figOS's RGB888 to the panel's RGB565 without a dither: greys are kept grey as they're drawn (core/gfx.h)
CFLAGS += -Dgfx_trunc=1
# temporary: the console's `spans` (board.c), the span loops timed
CFLAGS += -DFIG_SPAN_PROF
# the text layers' cache: 512 KB is an ESP32-S3's with 8 MB of PSRAM; figOS's whole heap here is 3.5 MB
CFLAGS += -D'TEXT_LAYER_BUDGET=(256 * 1024)'

# figOS: drawing, toolkit and system UI (tools/host/Makefile OS_SRCS) without Wi-Fi, figOS Link and QR, which
# the watch does not have (docs/specs/2026-12-19-figos-firmware-design.md, "Non-goals")
OS_SRCS = core/gfx.c core/imu.c core/watch.c core/place.c core/shapes.c core/shapes_ref.c core/text.c core/text_fonts.c core/theme.c \
          ui/spring.c ui/curved_text.c ui/scaling_list.c ui/icons.c ui/list.c ui/widgets.c ui/pill.c ui/circ.c ui/carousel.c \
          ui/dot_dial.c ui/wheels.c ui/mode_dial.c ui/thermo.c ui/ring.c ui/slices.c ui/pad.c ui/dialog.c ui/sheet.c ui/talkbar.c \
          ui/text_edit.c ui/textview.c ui/link_status.c ui/loading.c ui/menu.c ui/top_bar.c ui/app_icon.c \
          sys/nav.c sys/rotary.c sys/leds.c sys/os.c sys/recents.c sys/home.c sys/qs.c sys/settings_app.c sys/clock.c sys/datetime_ui.c \
          sys/notify.c sys/power.c sys/launcher.c sys/tour.c sys/face.c sys/settings_icon.c sys/perm.c sys/recovery.c \
          sys/recovery_ui.c sys/store_api.c sys/fig_err.c sys/wasm_apps.c \
          core/recstore.c core/store.c core/logring.c core/hwinfo.c core/cdinfo.c
# the apps that need nothing the watch lacks (Weather, Notes and Controller need the network, Lamp the LEDs:
# Weather and Notes are store apps here, wasm-apps/forecast and wasm-apps/voicenotes)
APPS = timer level flashlight heart activity workout sleep stress oxygen player
APP_DIRS = $(addprefix $(FIGOS)/apps/,$(APPS))
APP_SRCS = $(foreach d,$(APP_DIRS),$(wildcard $(d)/*.c))
PLATFORM_SRCS = $(wildcard $(CURDIR)/*.c)
# The fonts are not in the image: firmware/shell/build.rs packs them into target/figos-fonts.bin, which firmware/build puts
# on NOR after app.bin (blob, read in place), and links their symbols to those addresses. The tail of the
# NOR app partition holds 876 KiB, not every instance: one listed here is not packed; its role draws with the kept
# instance named after the colon (nearest weight and width; sizes lose their optical size). MonaSans is in the table
# but no role uses it.
GSF = GoogleSansFlex
FONT_ALIASES = \
  $(GSF)-w450-wd110-op16:$(GSF)-w450-wd110-op14 \
  $(GSF)-w500-wd110-op20:$(GSF)-w500-wd110-op18 $(GSF)-w500-wd110-op15:$(GSF)-w500-wd110-op18 \
  $(GSF)-w500-wd110-op13:$(GSF)-w500-wd110-op18 $(GSF)-w500-wd110-op12:$(GSF)-w500-wd110-op18 \
  $(GSF)-w500-wd104-op10:$(GSF)-w500-wd110-op18 \
  $(GSF)-w550-wd110-op24:$(GSF)-w550-wd110-op16 $(GSF)-w550-wd110-op14:$(GSF)-w550-wd110-op16 \
  $(GSF)-w599-wd100-op15:$(GSF)-w599-wd100-op18 $(GSF)-w650-wd110-op14:$(GSF)-w650-wd110-op16 \
  $(GSF)-w700-wd104-op10:$(GSF)-w700-wd110-op12 \
  $(GSF)-w580-wd110-op50-tnum:$(GSF)-w560-wd110-op60-tnum $(GSF)-w780-wd110-op50-tnum:$(GSF)-w760-wd110-op60-tnum \
  $(GSF)-w550-wd100-op30-tnum:$(GSF)-w550-wd100-op24-tnum $(GSF)-w750-wd100-op30-tnum:$(GSF)-w750-wd100-op24-tnum \
  MonaSans-Medium:$(GSF)-w500-wd110-op18 MonaSans-SemiBold:$(GSF)-w650-wd110-op16
FONTS = $(addprefix $(OS)/,$(shell sed -n 's/^ *"\(assets\/[^"]*\)".*/\1/p' $(OS)/assets/fonts/fonts.cmake))
# the platform's objects first: the linker takes the first member that defines a symbol, so with qs.o before findphone.o
# the OS's weak board_find_phone stayed and findphone.c was never linked
OBJS = $(patsubst $(CURDIR)/%.c,$(OUT)/platform/%.o,$(PLATFORM_SRCS)) \
       $(addprefix $(OUT)/os/,$(notdir $(OS_SRCS:.c=.o))) \
       $(foreach a,$(APPS),$(patsubst $(FIGOS)/apps/$(a)/%.c,$(OUT)/apps/$(a)/%.o,$(wildcard $(FIGOS)/apps/$(a)/*.c))) \
       $(OUT)/cJSON.o \
       $(patsubst $(WAMR_DIR)/%,$(OUT)/wamr/%.o,$(WAMR_SRCS) $(WAMR_INVOKE)) $(OUT)/wamr/wamr_wp2.o

# Installed apps (sys/wasm_apps.c, design/os/installable-apps.md): WAMR with the options every board uses (wamr.mk),
# for Thumb with the soft-float calling convention, on this folder's platform (wamr/: one thread, no files)
WAMR_DIR := $(FIGOS)/components/wamr
include $(WAMR_DIR)/wamr.mk
WAMR_PLAT_DEF = BH_PLATFORM_WP2
WAMR_TARGET = THUMB
WAMR_SRCS = $(addprefix $(WAMR_DIR)/,$(shell cat $(WAMR_DIR)/srcs.txt)) $(WAMR_CORE)/iwasm/interpreter/wasm_interp_fast.c \
            $(WAMR_CORE)/shared/platform/common/memory/mremap.c
WAMR_INVOKE = $(WAMR_CORE)/iwasm/common/arch/invokeNative_thumb.s
WAMR_INC = -I$(CURDIR)/wamr -I$(WAMR_CORE) -I$(WAMR_CORE)/iwasm/include -I$(WAMR_CORE)/iwasm/common \
           -I$(WAMR_CORE)/iwasm/interpreter -I$(WAMR_CORE)/shared/utils -I$(WAMR_CORE)/shared/mem-alloc \
           -I$(WAMR_CORE)/shared/platform/include
CFLAGS += -I$(WAMR_CORE)/iwasm/include

all: $(OUT)/libfigos.a $(OUT)/fonts.txt

$(OUT)/libfigos.a: $(OBJS) Makefile
	rm -f $@
	$(AR) rcs $@ $(OBJS)

# for shell/build.rs: every font file, then "alias <dropped name> <kept name>" lines
$(OUT)/fonts.txt: Makefile
	@mkdir -p $(@D)
	printf '%s\n' $(FONTS) $(foreach a,$(FONT_ALIASES),"alias $(subst :, ,$(a))") > $@

vpath %.c $(OS)/core $(OS)/ui $(OS)/sys
# a header changed (a struct's size): everything that may include it is built again
HDRS = $(wildcard $(OS)/*/*.h) $(foreach d,$(APP_DIRS),$(wildcard $(d)/*.h))
$(OUT)/os/%.o: %.c $(HDRS) Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/apps/%.o: $(FIGOS)/apps/%.c $(HDRS) Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/platform/%.o: $(CURDIR)/%.c $(wildcard $(CURDIR)/*.h) $(HDRS) Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/cJSON.o: $(FIGOS)/tools/host/third_party/cJSON/cJSON.c Makefile
	@mkdir -p $(@D)
	$(CC) $(ARCH) -std=gnu11 -Os -ffunction-sections -fdata-sections -DCJSON_NESTING_LIMIT=32 -c $< -o $@
$(OUT)/wamr/%.c.o: $(WAMR_DIR)/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(ARCH) $(WAMR_CFLAGS) -I$(FIGOS)/tools/host/stubs -c $< -o $@
$(OUT)/wamr/%.s.o: $(WAMR_DIR)/%.s Makefile
	@mkdir -p $(@D)
	$(CC) $(ARCH) -x assembler-with-cpp -c $< -o $@
$(OUT)/wamr/wamr_wp2.o: $(CURDIR)/wamr/wamr_wp2.c $(CURDIR)/wamr/platform_internal.h Makefile
	@mkdir -p $(@D)
	$(CC) $(ARCH) $(WAMR_CFLAGS) -I$(FIGOS)/tools/host/stubs -c $< -o $@
clean:
	rm -rf $(OUT)
.PHONY: all clean
