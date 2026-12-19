/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Small XNU loader for the Doogee T30 Pro. The bootloader starts it as if it were the Linux kernel: EL1, MMU and
 * caches off, x0 = device tree. build.py appends the kernel's segments and the Apple device tree.
 *
 * It finds the largest run of memory above 4 GiB that the bootloader's device tree leaves free, copies the kernel
 * there, writes the boot arguments behind it, and jumps. Every step is drawn on the bootloader's framebuffer.
 * The free runs below that (RAM less everything the device tree reserves, as Linux sees it) go into the Apple device tree's
 * /chosen/darwinboot-memory-outside: the kernel makes them VM memory once its VM is up (memory-outside=0: not).
 */
#include "font.h"
#include "payload.h"
typedef unsigned char u8; typedef unsigned short u16; typedef unsigned int u32; typedef unsigned long u64;
#define FB	0xfce2c000UL	/* fb_base in the bootloader log */
#define W	1600
#define H	2560
#define WDT	0x10007000UL	/* watchdog@10007000, Linux mtk_wdt.c */
#define ALIGN_BASE	0x2000000UL
#define PAGE	0x4000UL
#ifndef HOLD_SECONDS
#define HOLD_SECONDS	5
#endif
#define RD(a)	(*(volatile u32 *)(a))
#define SYS(r)	({ u64 v_; __asm__ volatile("mrs %0, " #r : "=r"(v_)); v_; })
#define UP(v, a)	(((v) + (a) - 1) & ~((a) - 1))

struct seg { u64 vmaddr, vmsize, off, size; };
struct payload {
	u64 magic, nseg, virt_base, entry, kernel_end, adt_off, adt_size, total;
	struct { u64 base, size, slot; } extra[2];	/* root disk and trust cache; slot: where the device tree names them */
	u64 outside_slot, outside_pairs;		/* /chosen/darwinboot-memory-outside in the device tree (0: none) */
	char cmdline[1024];
	struct seg seg[];
};
struct boot_args {			/* pexpert/pexpert/arm64/boot.h, revision 2 version 2 */
	u16 revision, version;
	u64 virt_base, phys_base, mem_size, top;
	struct { u64 base, display, row_bytes, width, height, depth; } video;
	u32 machine;
	u64 adt;
	u32 adt_size;
	char cmdline[1024];
	u64 flags, mem_actual;
};
_Static_assert(__builtin_offsetof(struct boot_args, cmdline) == 108, "boot_args");
_Static_assert(sizeof(struct boot_args) == 1152, "boot_args");
extern u8 _end[] __attribute__((visibility("hidden")));	/* reached PC-relative: nothing relocates this image */

static int row;
static void fill(int x, int y, int w, int h, u32 c)
{
	for (int j = y; j < y + h; j++) {
		volatile u32 *d = (volatile u32 *)(FB + (u64)W * 4 * j);
		for (int i = x; i < x + w; i++)
			d[i] = c;
	}
}
static void text(int x, int y, const char *s, u32 c)
{
	for (; *s; s++, x += FW * 3)
		for (int j = 0; j < FH; j++)
			for (int i = 0; i < FW; i++)
				if (font[(*s - 32) * FH + j] >> (FW - 1 - i) & 1)
					fill(x + i * 3, y + j * 3, 3, 3, c);
}
static void hex(char *o, u64 v)
{
	for (int i = 0; i < 16; i++) {
		int n = v >> (60 - 4 * i) & 15;
		o[i] = n < 10 ? '0' + n : 'A' + n - 10;
	}
	o[16] = 0;
}
static void line2(const char *name, u64 a, u64 b, int two, u32 c)
{
	char s[17];
	int y = 40 + row++ * 38;
	text(40, y, name, c);
	hex(s, a); text(560, y, s, 0xffffff00);
	if (two) { hex(s, b); text(900, y, s, 0xffffff00); }
}
#define line(n, v)	line2(n, v, 0, 0, 0xffffffff)
static void kick(void)
{
#if WATCHDOG
	RD(WDT + 8) = 0x1971;
#endif
}
static void stop(const char *why)
{
	text(40, 40 + row++ * 38, why, 0xffff4040);
	for (;;) ;		/* the watchdog resets the tablet, and slot b starts */
}
void fault(u64 n, u64 esr, u64 elr, u64 far)
{
	static int nested;
	if (!nested++) { line("FAULT VECTOR", n); line2("ESR ELR", esr, elr, 1, 0xffff4040); line("FAR", far); }
	for (;;) ;
}

static u32 be(u64 a)
{
	const volatile u8 *p = (const volatile u8 *)a;
	return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}
static u64 be64(u64 a) { return (u64)be(a) << 32 | be(a + 4); }
static int same(u64 a, const char *s)
{
	const volatile char *p = (const volatile char *)a;
	while (*s && *p == *s) { p++; s++; }
	return *p == *s;
}
static int starts(u64 a, const char *s)
{
	const volatile char *p = (const volatile char *)a;
	while (*s && *p == *s) { p++; s++; }
	return !*s;
}

struct range { u64 base, end; };
static struct range ram[8], held[96];
static int nram, nheld;
static void hold(u64 base, u64 size)
{
	if (!size) return;
	if (nheld == 96) stop("TOO MANY RESERVED RANGES");
	held[nheld++] = (struct range){ base, base + size };
}
static void read_tree(u64 f)
{
	if (be(f) != 0xd00dfeed) stop("NO DEVICE TREE");
	hold(f, be(f + 4));
	for (u64 r = f + be(f + 16); be64(r + 8); r += 16)
		hold(be64(r), be64(r + 8));
	u64 p = f + be(f + 8), end = p + be(f + 36), st = f + be(f + 12);
	int depth = 0, in_memory = 0, in_reserved = 0;
	while (p < end) {
		u32 t = be(p); p += 4;
		if (t == 1) {
			depth++;
			if (depth == 2) { in_memory = starts(p, "memory"); in_reserved = same(p, "reserved-memory"); }
			while (*(const volatile char *)p) p++;
			p = (p + 4) & ~3UL;
		} else if (t == 2) {
			depth--;
		} else if (t == 3) {
			u32 l = be(p); u64 nm = st + be(p + 4); p += 8;
			if (same(nm, "reg"))
				for (u32 i = 0; i + 16 <= l; i += 16) {
					u64 b = be64(p + i), n = be64(p + i + 8);
					if (in_memory && depth == 2 && n && nram < 8) ram[nram++] = (struct range){ b, b + n };
					if (in_reserved && depth == 3) hold(b, n);
				}
			p = (p + l + 3) & ~3UL;
		} else if (t == 9)
			break;
	}
}
/* The largest free run above `floor` inside RAM. */
static struct range largest(u64 floor)
{
	struct range best = { 0, 0 };
	for (int i = 0; i < nram; i++) {
		u64 at = ram[i].base > floor ? ram[i].base : floor;
		while (at < ram[i].end) {
			u64 next = ram[i].end, skip = 0;
			for (int j = 0; j < nheld; j++) {
				if (held[j].base <= at && at < held[j].end) { if (held[j].end > skip) skip = held[j].end; }
				else if (held[j].base > at && held[j].base < next) next = held[j].base;
			}
			if (skip) { at = skip; continue; }
			u64 b = UP(at, ALIGN_BASE), e = next & ~(ALIGN_BASE - 1);
			if (e > b && e - b > best.end - best.base) best = (struct range){ b, e };
			at = next;
		}
	}
	return best;
}
/* The free runs of RAM below `top`, as (base, size) pairs into `slot` (4-byte aligned), at most `max`. Returns the bytes. */
static u64 outside(u64 top, u64 slot, u64 max, u64 *runs)
{
	u64 total = 0, n = 0;
	for (int i = 0; i < nram; i++) {
		u64 at = ram[i].base, lim = ram[i].end < top ? ram[i].end : top;
		while (at < lim) {
			u64 next = lim, skip = 0;
			for (int j = 0; j < nheld; j++) {
				if (held[j].base <= at && at < held[j].end) { if (held[j].end > skip) skip = held[j].end; }
				else if (held[j].base > at && held[j].base < next) next = held[j].base;
			}
			if (skip) { at = skip; continue; }
			u64 b = UP(at, PAGE), e = next & ~(PAGE - 1);
			if (e > b && n < max) {
				u64 v[2] = { b, e - b };
				for (int k = 0; k < 4; k++) ((volatile u32 *)(slot + n * 16))[k] = ((u32 *)v)[k];
				n++; total += e - b;
			}
			at = next;
		}
	}
	*runs = n;
	return total;
}
/* A hexadecimal boot argument NAME=0x... (0 when missing). */
static u64 arg(const char *cmd, const char *name)
{
	for (const char *c = cmd; *c; c++) {
		if (c != cmd && c[-1] != ' ') continue;
		const char *s = name, *q = c;
		while (*s && *q == *s) { s++; q++; }
		if (*s || *q != '=') continue;
		q++; if (q[0] == '0' && (q[1] == 'x' || q[1] == 'X')) q += 2;
		u64 v = 0;
		for (;; q++) {
			int d = *q >= '0' && *q <= '9' ? *q - '0' : *q >= 'a' && *q <= 'f' ? *q - 'a' + 10 : *q >= 'A' && *q <= 'F' ? *q - 'A' + 10 : -1;
			if (d < 0) return v;
			v = v << 4 | (u64)d;
		}
	}
	return 0;
}
static void discard(u64 a, u64 n)
{
	for (u64 e = a + n; a < e; a += 64) __asm__ volatile("dc civac, %0" :: "r"(a));
	__asm__ volatile("dsb sy");
}
static void copy(u64 d, u64 s, u64 n)
{
	for (u64 i = 0; i < n; i += 8) *(volatile u64 *)(d + i) = *(volatile u64 *)(s + i);
}
static void zero(u64 d, u64 n)
{
	for (u64 i = 0; i < n; i += 8) *(volatile u64 *)(d + i) = 0;
}
void loader_main(u64 dtb, u64 el, u64 base)
{
#if WATCHDOG
	/* Longest period the register allows (31 s). The loader and kernel never stop it: a hang returns to Android. */
	RD(WDT + 4) = (31 << 6) << 5 | 8;
	RD(WDT + 8) = 0x1971;
	RD(WDT) = 0x22000000 | (RD(WDT) & 0xff) | 1;
#endif
	fill(0, 0, W, H, 0xff101020);
	text(40, 40 + row++ * 38, "DOOGEE T30 PRO XNU LOADER", 0xff00ff00);
	if ((el >> 2 & 3) != 1) stop("NOT AT EL1");
	const struct payload *p = (const struct payload *)_end;
	if (p->magic != 0x4c50554e58303354UL) stop("NO PAYLOAD");
	hold(base, (u64)_end - base + p->total);
	hold(FB, FB_SIZE);
	read_tree(dtb);
	for (int i = 0; i < nram; i++) line2("RAM", ram[i].base, ram[i].end, 1, 0xffffffff);
	for (int i = 0; i < nheld; i++) line2("RESERVED", held[i].base, held[i].end, 1, 0xffa0a0a0);
	struct range m = largest(0x100000000UL);
	line2("KERNEL MEMORY", m.base, m.end, 1, 0xff00ff00);
	u64 need = UP(p->kernel_end - p->virt_base, PAGE) + p->adt_size + 4 * PAGE;
	if (m.end - m.base < 0x40000000UL || m.end - m.base < need + 0x400000) stop("NOT ENOUGH MEMORY");

	/* XNU maps itself with 2 MiB blocks, so the physical base keeps the virtual base's offset in its block. */
	u64 phys = m.base + (p->virt_base & 0x1fffff), size = m.end - m.base - 0x200000;
	u64 slide = phys - p->virt_base;			/* physical = virtual + slide */
	discard(m.base, need + 0x200000);
	zero(m.base, need + 0x200000);
	for (u64 i = 0; i < p->nseg; i++)
		copy(p->seg[i].vmaddr + slide, (u64)p + p->seg[i].off, p->seg[i].size);
	u64 adt = UP(p->kernel_end + slide, PAGE), ba = UP(adt + p->adt_size, PAGE);
	copy(adt, (u64)p + p->adt_off, p->adt_size);
	for (int n = 0; n < 2; n++) {		/* /chosen/memory-map; a slot may be only 4-byte aligned */
		u64 v[2] = { p->extra[n].base + slide, p->extra[n].size };
		if (!v[1]) continue;
		for (int i = 0; i < 4; i++) ((volatile u32 *)(adt + p->extra[n].slot))[i] = ((u32 *)v)[i];
		line2(n ? "TRUST CACHE" : "ROOT DISK", v[0], v[0] + v[1], 1, 0xffffffff);
	}
	if (p->outside_slot) {		/* the console ring the kernel keeps (pstore-console=) is not free memory either */
		hold(arg(p->cmdline, "pstore-console") & ~(PAGE - 1), UP(arg(p->cmdline, "pstore-console-size") + PAGE, PAGE));
		u64 runs, total = outside(m.base, adt + p->outside_slot, p->outside_pairs, &runs);
		line2("OUTSIDE RUNS MEMORY", runs, total, 1, 0xff00ff00);
	}
	volatile struct boot_args *a = (volatile struct boot_args *)ba;
	a->revision = 2; a->version = 2;
	a->virt_base = p->virt_base; a->phys_base = phys; a->mem_size = size; a->top = ba + PAGE;
	a->video.base = FB; a->video.display = 1; a->video.row_bytes = W * 4;
	a->video.width = W; a->video.height = H; a->video.depth = 32;
	a->adt = adt - slide; a->adt_size = p->adt_size;
	for (int i = 0; i < 1023 && p->cmdline[i]; i++) a->cmdline[i] = p->cmdline[i];
	a->mem_actual = size;
	line2("ARGS ENTRY", ba, p->entry + slide, 1, 0xffffffff);
	text(40, 40 + row++ * 38, "STARTING XNU", 0xff00ff00);
	/* Leave time to see this screen, and show that it stays up without help. */
	for (u64 t = SYS(cntvct_el0) + HOLD_SECONDS * SYS(cntfrq_el0); SYS(cntvct_el0) < t;) kick();
	/* XNU unmasks interrupts before its GIC driver starts: let nothing the bootloader left enabled through. */
	__asm__ volatile("msr S3_0_C12_C12_5, %0; isb; msr S3_0_C12_C12_7, xzr; msr cntv_ctl_el0, xzr; msr cntp_ctl_el0, xzr; isb"
	    :: "r"(SYS(S3_0_C12_C12_5) | 1));	/* ICC_SRE_EL1.SRE, ICC_IGRPEN1_EL1 */
	kick();
	__asm__ volatile("dsb sy; ic iallu; dsb sy; isb");
	((void (*)(u64))(p->entry + slide))(ba);
	stop("XNU RETURNED");
}
