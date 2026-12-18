// SPDX-License-Identifier: BSD-2-Clause-Patent
// First program for the test root disk (/sbin/launchd): static, plain arm64. Opens the console, says hello, stays alive.
.globl start
.align 2
start:
	adr	x0, console
	mov	x1, #2			// O_RDWR
	mov	x2, #0
	mov	x16, #5			// open
	svc	#0x80
	b.cs	fail
	mov	x19, x0
again:	mov	x0, x19
	adr	x1, hello
	mov	x2, #43
	mov	x16, #4			// write
	svc	#0x80
wait:	mov	x0, #0			// select(0, 0, 0, 0, &5 s)
	mov	x1, #0
	mov	x2, #0
	mov	x3, #0
	adr	x4, five
	mov	x16, #93
	svc	#0x80
	b	again
fail:	mov	x16, #1			// exit(errno): XNU then panics and shows the number
	svc	#0x80
.align 3
five:	.quad 5, 0
console: .asciz "/dev/console"
hello:	.ascii "T30 PRO: hello from the first user program\n"
