/* time is linked at TIME_BASE + PART_IMAGE_OFFSET, identity mapped. */
ENTRY(_start)
SECTIONS
{
    . = 0x01100000;
    .text : {
        KEEP(*(.multiboot2))
        *(.text.boot)
        *(.text .text.*)
    }
    . = ALIGN(4096);
    .handoff : { KEEP(*(.handoff)) }
    . = ALIGN(4096);
    /* RODATA_PAD moves the constants away from the code by a few cache
       lines when a layout happens to put forbidden bytes into the code
       (tools/link-clean.py) */
    . = . + RODATA_PAD;
    .rodata : { *(.rodata .rodata.*) }
    . = ALIGN(4096);
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }
    _kernel_end = ALIGN(4096);
    /DISCARD/ : { *(.eh_frame) *(.note .note.*) *(.comment) }
}
