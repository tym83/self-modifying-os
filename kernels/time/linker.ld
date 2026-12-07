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
    .rodata : { *(.rodata .rodata.*) }
    . = ALIGN(4096);
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }
    _kernel_end = ALIGN(4096);
    /DISCARD/ : { *(.eh_frame) *(.note .note.*) *(.comment) }
}
