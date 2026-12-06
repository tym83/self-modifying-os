/* The handoff blob: entry table first, then code and the trampoline. */
SECTIONS
{
    . = BASE;
    .blob : {
        KEEP(*(.text.head))
        *(.text .text.*)
        *(.rodata .rodata.*)
    }
    .data : { *(.data .data.* .bss .bss.* COMMON .got .got.plt) }
    /DISCARD/ : { *(.eh_frame) *(.comment) *(.note .note.*) }
}
ASSERT(SIZEOF(.data) == 0, "the handoff blob must not have writable data");
