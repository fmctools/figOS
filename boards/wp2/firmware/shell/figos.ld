/* The figOS image (S.pkg): linked at 0, relocated by the stub when it loads it (cmf-watch-sdk wp2-core load.rs).
   Its entry is view 16's proc (src/main.rs figos_view), first in the image. */
MEMORY
{
  APP (rwx) : ORIGIN = 0, LENGTH = 0x400000
}

ENTRY(figos_view)

SECTIONS
{
  .entry : { KEEP(*(.entry)) } > APP
  .text : { *(.text .text.*) } > APP
  .rodata : { *(.rodata .rodata.*) } > APP
  .data : { *(.data .data.*) *(.bss .bss.* COMMON) } > APP
  /DISCARD/ : { *(.ARM.exidx .ARM.exidx.* .ARM.extab.*) }
}
