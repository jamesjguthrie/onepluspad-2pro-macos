/* SPDX-License-Identifier: BSD-2-Clause-Patent */
SECTIONS {
	. = 0;
	.head : { *(.head) }
	.text : { *(.text*) }
	.rodata : { *(.rodata*) }
	.data : { *(.data*) *(.got*) }
	.bss : { *(.bss*) *(COMMON) . = ALIGN(16); . += 0x4000; _stack_top = .; }
	. = ALIGN(4096); _end = .;
	/DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.dyn*) *(.gnu*) *(.hash) }
}
