/* Flat, position-independent (PC-relative only) stage0 image linked at 0. */
ENTRY(_start)
SECTIONS
{
	. = 0;
	.text : { KEEP(*(.text.head)) *(.text .text.*) }
	.rodata : { *(.rodata .rodata.*) }
	.data : { *(.data .data.*) }
	. = ALIGN(16);
	__bss_start = .;
	.bss (NOLOAD) : { *(.bss .bss.*) *(COMMON) }
	_end = .;
	/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
	ASSERT(_end <= 0x200000, "stage0 overlaps the embedded Linux Image")
}
