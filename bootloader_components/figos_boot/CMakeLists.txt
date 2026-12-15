# figOS's bootloader hooks (bootloader_hooks.h): the flash chip's own reset at every boot, and a line saying why the
# chip reset. A project adds this folder with idf_build_set_property(BOOTLOADER_EXTRA_COMPONENT_DIRS … APPEND).
idf_component_register(SRCS "figos_boot.c" REQUIRES bootloader_support esp_rom spi_flash)
