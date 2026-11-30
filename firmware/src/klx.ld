/* KLX extension: placed right after the stock 1.2.1 application image */
MEMORY
{
  FLASH (rx)  : ORIGIN = 0x08036C00, LENGTH = 0x0803C000 - 0x08036C00
  RAM   (rw)  : ORIGIN = 0x20020000, LENGTH = 0x2000
}
SECTIONS
{
  .text : {
    KEEP(*(.text.klx_init))
    *(.text*)
    *(.rodata*)
    . = ALIGN(8);
  } > FLASH
  .data : { *(.data*) } > FLASH
  .bss (NOLOAD) : {
    . = ALIGN(4);
    __klx_bss_start = .;
    *(.bss*) *(COMMON)
    . = ALIGN(4);
    __klx_bss_end = .;
  } > RAM
  /DISCARD/ : { *(.ARM.exidx*) *(.ARM.attributes) *(.comment) }
}
ASSERT(SIZEOF(.data) == 0, "KLX must not have initialised .data (nobody copies it)")
