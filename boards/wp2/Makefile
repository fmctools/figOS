# libfigos.a: figOS built for the CMF Watch Pro 2 with this folder's board layer. The firmware around it (the stock
# core, its loader and the Rust entry that calls the loader's services, wp2.h) is github.com/fmctools/cmf-watch-sdk,
# firmwares/figos, which has this fork as third_party/figOS.
# figOS is compiled as its host simulator compiles it (HOST=1: no ESP-IDF; tools/host/Makefile is the reference for
# the source list and flags); the platform layer plays what the simulator's tools/host/src plays, on the watch.
#   make -C boards/wp2 OUT=<dir>     (cmf-watch-sdk firmwares/figos/shell/build.rs runs it)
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
# FIGOS_LOG=1 scripts/build-figos: figOS's info log too (boards/wp2/rtos.c host_log); ponytail: only rtos.c reads it, so
# touch rtos.c when switching. -O2, not -Os: frames ~10 % faster in the emulator for 80 KB more image
CFLAGS += $(if $(FIGOS_LOG),-DWP2_LOG_INFO)

# figOS: drawing, toolkit and system UI (tools/host/Makefile OS_SRCS) without Wi-Fi, figOS Link, QR and WASM, which
# the watch does not have (docs/specs/2026-12-19-figos-firmware-design.md, "Non-goals")
OS_SRCS = core/gfx.c core/imu.c core/place.c core/shapes.c core/shapes_ref.c core/text.c core/text_fonts.c core/theme.c \
          ui/spring.c ui/curved_text.c ui/scaling_list.c ui/icons.c ui/list.c ui/widgets.c ui/pill.c ui/circ.c ui/carousel.c \
          ui/dot_dial.c ui/wheels.c ui/mode_dial.c ui/thermo.c ui/ring.c ui/slices.c ui/pad.c ui/dialog.c ui/sheet.c ui/talkbar.c \
          ui/text_edit.c ui/textview.c ui/link_status.c ui/loading.c ui/menu.c ui/top_bar.c ui/app_icon.c \
          sys/nav.c sys/rotary.c sys/leds.c sys/os.c sys/home.c sys/qs.c sys/settings_app.c sys/clock.c sys/datetime_ui.c \
          sys/notify.c sys/power.c sys/launcher.c sys/tour.c sys/face.c sys/settings_icon.c sys/perm.c sys/recovery.c \
          sys/recovery_ui.c sys/store_api.c sys/fig_err.c sys/wasm_none.c \
          core/part.c core/recstore.c core/store.c core/logring.c core/hwinfo.c core/cdinfo.c
# the apps that need nothing the watch lacks (Weather and Controller need the network, Lamp the LEDs)
APPS = timer orbit pomodoro tiles level tiltmaze notes
APP_DIRS = $(addprefix $(FIGOS)/apps/,$(APPS))
APP_SRCS = $(foreach d,$(APP_DIRS),$(wildcard $(d)/*.c))
PLATFORM_SRCS = $(wildcard $(CURDIR)/*.c)
# The fonts are not in the image: shell/build.rs packs them into target/figos-fonts.bin, which the figOS firmware puts
# on NOR after app.bin (firmware.toml blob, read in place), and links their symbols to those addresses. The tail of the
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
OBJS = $(addprefix $(OUT)/os/,$(notdir $(OS_SRCS:.c=.o))) \
       $(foreach a,$(APPS),$(patsubst $(FIGOS)/apps/$(a)/%.c,$(OUT)/apps/$(a)/%.o,$(wildcard $(FIGOS)/apps/$(a)/*.c))) \
       $(patsubst $(CURDIR)/%.c,$(OUT)/platform/%.o,$(PLATFORM_SRCS)) $(OUT)/cJSON.o

all: $(OUT)/libfigos.a $(OUT)/fonts.txt

$(OUT)/libfigos.a: $(OBJS) Makefile
	rm -f $@
	$(AR) rcs $@ $(OBJS)

# for shell/build.rs: every font file, then "alias <dropped name> <kept name>" lines
$(OUT)/fonts.txt: Makefile
	@mkdir -p $(@D)
	printf '%s\n' $(FONTS) $(foreach a,$(FONT_ALIASES),"alias $(subst :, ,$(a))") > $@

vpath %.c $(OS)/core $(OS)/ui $(OS)/sys
$(OUT)/os/%.o: %.c Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/apps/%.o: $(FIGOS)/apps/%.c Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/platform/%.o: $(CURDIR)/%.c $(wildcard $(CURDIR)/*.h) Makefile
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -c $< -o $@
$(OUT)/cJSON.o: $(FIGOS)/tools/host/third_party/cJSON/cJSON.c Makefile
	@mkdir -p $(@D)
	$(CC) $(ARCH) -std=gnu11 -Os -ffunction-sections -fdata-sections -DCJSON_NESTING_LIMIT=32 -c $< -o $@
clean:
	rm -rf $(OUT)
.PHONY: all clean
