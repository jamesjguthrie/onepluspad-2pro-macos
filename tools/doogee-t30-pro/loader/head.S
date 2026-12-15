/* SPDX-License-Identifier: BSD-2-Clause-Patent */
	.section .head, "ax"
	.globl _head
_head:	b	_start
	.long	0
	.quad	0			/* text_offset */
	.quad	_end - _head		/* image_size */
	.quad	0xa			/* little endian, 4K, any address */
	.quad	0, 0, 0
	.ascii	"ARM\x64"
	.long	0
_start:	msr	daifset, #0xf
	mov	x19, x0
	mrs	x20, CurrentEL
	msr	spsel, #1
	adrp	x1, _stack_top
	add	x1, x1, :lo12:_stack_top
	mov	sp, x1
	cmp	x20, #4
	b.ne	1f
	adrp	x1, vectors
	add	x1, x1, :lo12:vectors
	msr	vbar_el1, x1
	isb
1:	mov	x0, x19
	mov	x1, x20
	adr	x2, _head
	bl	loader_main
2:	wfe
	b	2b
	.macro vent n
	.balign 0x80
	mov	x0, #\n
	mrs	x1, esr_el1
	mrs	x2, elr_el1
	mrs	x3, far_el1
	b	fault
	.endm
	.balign 0x800
vectors:
	.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
	vent \n
	.endr
