/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* First-code probe for the Doogee T30 Pro: draw on the bootloader's framebuffer, then reset. MMU and caches off. */
#include "font.h"
typedef unsigned int u32; typedef unsigned long u64;
#define FB	0xfce2c000UL	/* fb_base in the bootloader log */
#define W	1600
#define H	2560
#define PAGES	3		/* the 0x30d4000-byte reservation holds three full screens */
#define WDT	0x10007000UL	/* watchdog@10007000; register layout as in Linux mtk_wdt.c */
#define SECONDS	45
#define RD(a)	(*(volatile u32 *)(a))
#define SYS(r)	({ u64 v_; __asm__ volatile("mrs %0, " #r : "=r"(v_)); v_; })
static int row;

static void fill(int x, int y, int w, int h, u32 c)
{
	for (int p = 0; p < PAGES; p++)
		for (int j = y; j < y + h; j++) {
			volatile u32 *d = (volatile u32 *)(FB + (u64)W * 4 * (p * H + j));
			for (int i = x; i < x + w; i++)
				d[i] = c;
		}
}
static void text(int x, int y, const char *s, u32 c)
{
	for (; *s; s++, x += FW * 4)
		for (int j = 0; j < FH; j++)
			for (int i = 0; i < FW; i++)
				if (font[(*s - 32) * FH + j] >> (FW - 1 - i) & 1)
					fill(x + i * 4, y + j * 4, 4, 4, c);
}
static void hex(char *o, u64 v)
{
	for (int i = 0; i < 16; i++) {
		int n = v >> (60 - 4 * i) & 15;
		o[i] = n < 10 ? '0' + n : 'A' + n - 10;
	}
	o[16] = 0;
}
static void line(const char *name, u64 v)
{
	char b[17];
	int y = 900 + row++ * 56;
	hex(b, v);
	text(60, y, name, 0xffffffff);
	text(700, y, b, 0xffffff00);
}
static u32 be(u64 a)
{
	const volatile unsigned char *p = (const volatile unsigned char *)a;
	return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}
static int same(u64 a, const char *s)
{
	const volatile char *p = (const volatile char *)a;
	while (*s && *p == *s) { p++; s++; }
	return *p == *s;
}
static void memory(u64 f)
{
	if (be(f) != 0xd00dfeed)
		return;
	u64 p = f + be(f + 8), end = p + be(f + 36), st = f + be(f + 12);
	int depth = 0, in = 0;
	while (p < end) {
		u32 t = be(p); p += 4;
		if (t == 1) {
			const volatile char *n = (const volatile char *)p;
			depth++;
			in = depth == 2 && n[0] == 'm' && n[1] == 'e' && n[2] == 'm' && n[3] == 'o' && n[4] == 'r' && n[5] == 'y';
			while (*(const volatile char *)p) p++;
			p = (p + 4) & ~3UL;
		} else if (t == 2) {
			depth--; in = 0;
		} else if (t == 3) {
			u32 l = be(p); u64 nm = st + be(p + 4); p += 8;
			if (in && same(nm, "reg"))
				for (u32 i = 0; i + 16 <= l && i < 96; i += 16) {
					line("RAM BASE", (u64)be(p + i) << 32 | be(p + i + 4));
					line("RAM SIZE", (u64)be(p + i + 8) << 32 | be(p + i + 12));
				}
			p = (p + l + 3) & ~3UL;
		} else if (t != 4)
			break;
	}
}
static void reset(void)
{
	for (;;) {
		RD(WDT + 0x14) = 0x1209;
		for (volatile int i = 0; i < 100000; i++) ;
	}
}
void fault(u64 n, u64 esr, u64 elr, u64 far)
{
	static int nested;
	if (!nested++) {
		row = 22;
		line("FAULT VECTOR", n); line("ESR", esr); line("ELR", elr); line("FAR", far);
	}
	for (;;) ;	/* the watchdog resets the tablet */
}
void probe_main(u64 dtb, u64 el, u64 base)
{
	u32 mode = RD(WDT), len = RD(WDT + 4);
	RD(WDT + 4) = (31 << 6) << 5 | 8;		/* 31 s, the longest the register allows */
	RD(WDT + 8) = 0x1971;
	RD(WDT) = 0x22000000 | (mode & 0xff) | 1;

	fill(0, 0, W, H, 0xff101020);
	static const u32 bar[8] = { 0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff, 0xffffff00, 0xff00ffff, 0xffff00ff, 0xff808080 };
	for (int i = 0; i < 8; i++)
		fill(i * 200, 0, 200, 500, bar[i]);
	fill(0, 0, W, 8, 0xffffffff); fill(0, H - 8, W, 8, 0xffffffff);
	fill(0, 0, 8, H, 0xffffffff); fill(W - 8, 0, 8, H, 0xffffffff);
	text(60, 560, "BARS: RED GREEN BLUE WHITE", 0xffffffff);
	text(60, 616, "YELLOW CYAN MAGENTA GREY", 0xffffffff);
	text(60, 740, "DOOGEE T30 PRO FIRST CODE", 0xff00ff00);
	line("EXCEPTION LEVEL", el >> 2 & 3);
	line("LOAD ADDRESS", base);
	line("DEVICE TREE", dtb);
	line("MIDR", SYS(midr_el1)); line("MPIDR", SYS(mpidr_el1));
	line("COUNTER HZ", SYS(cntfrq_el0));
	if ((el >> 2 & 3) == 1) {
		line("SCTLR", SYS(sctlr_el1)); line("TCR", SYS(tcr_el1));
	}
	line("MMFR0", SYS(id_aa64mmfr0_el1)); line("ISAR1", SYS(id_aa64isar1_el1));
	line("WDT MODE", mode); line("WDT LENGTH", len);
	memory(dtb);
	for (int s = SECONDS; s > 0; s--) {
		char b[3] = { '0' + s / 10, '0' + s % 10, 0 };
		fill(700, 2420, 200, 60, 0xff101020);
		text(60, 2420, "RESTART IN", 0xffffffff); text(700, 2420, b, 0xff00ff00);
		RD(WDT + 8) = 0x1971;
		u64 t = SYS(cntvct_el0), hz = SYS(cntfrq_el0);
		while (SYS(cntvct_el0) - t < hz) ;
	}
	reset();
}
