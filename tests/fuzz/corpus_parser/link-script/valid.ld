ENTRY(main)
SECTIONS
{
  . = 0x400000;
  .text 0x401000 : { *(.text*) }
  .rodata : { *(.rodata*) }
  .data : { *(.data*) }
  .bss : { *(.bss*) }
}
