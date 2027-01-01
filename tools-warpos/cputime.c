/*
 * How many clocks do instructions take? Counted with the beam position, interrupts
 * and DMA are off. Each one is measured with 10 and with 30 copies in a loop which fits
 * into the instruction cache of a 68020; the difference is the time of 20.
 *
 * m68k-amigaos-gcc -noixemul -m68060 -O2 cputime.c -o cputime
 * cputime <clock in kHz>, 14187 for an A1200. The result is in T:cputime.log
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <stdlib.h>
#include <string.h>

#define POS (*(volatile ULONG *) 0xdff004)

/* a0 = fast RAM, a1 = chip RAM, a2 = fast RAM, d0-d5 = data. The last number is what
 * the manual of the 68020 says for the "cache case", 0 = nothing to compare with. */
static struct { const char *name; UWORD n, op[4]; WORD expect; } tests[] = {
    { "nop                ", 1, { 0x4e71 }, 2 },
    { "move.l d0,d1       ", 1, { 0x2200 }, 2 },
    { "moveq #1,d0        ", 1, { 0x7001 }, 2 },
    { "add.l d0,d1        ", 1, { 0xd280 }, 2 },
    { "addq.l #1,d0       ", 1, { 0x5280 }, 2 },
    { "add.l #x,d1        ", 3, { 0x0681, 1, 2 }, 6 },
    { "swap d0            ", 1, { 0x4840 }, 4 },
    { "exg d0,d1          ", 1, { 0xc141 }, 2 },
    { "lsl.l #1,d0        ", 1, { 0xe388 }, 4 },
    { "lsl.l d2,d0        ", 1, { 0xe5a8 }, 6 },
    { "asl.l #1,d0        ", 1, { 0xe380 }, 8 },
    { "rol.l #1,d0        ", 1, { 0xe398 }, 8 },
    { "mulu.w d2,d0       ", 1, { 0xc0c2 }, 27 },
    { "mulu.l d2,d0       ", 2, { 0x4c02, 0x0000 }, 43 },
    { "divu.w d3,d4       ", 1, { 0x88c3 }, 44 },
    { "divu.l d3,d4       ", 2, { 0x4c43, 0x4004 }, 78 },
    { "lea 4(a0),a3       ", 2, { 0x47e8, 4 }, 4 },
    { "lea 4(a0,d5.l*4),a3", 2, { 0x47f0, 0x5c04 }, 6 },
    { "bfextu d0{4:8},d1  ", 2, { 0xe9c0, 0x1108 }, 8 },
    { "bra.s *+2+nop      ", 2, { 0x6002, 0x4e71 }, 6 },
    { "beq.s (not taken)  ", 1, { 0x6702 }, 4 },
    { "move.l (a0),d0 fast", 1, { 0x2010 }, 6 },
    { "move.l d0,(a0) fast", 1, { 0x2080 }, 4 },
    { "move.l (a0),(a2) f ", 1, { 0x2490 }, 7 },
    { "add.l (a0),d0 fast ", 1, { 0xd090 }, 6 },
    { "add.l d0,(a0) fast ", 1, { 0xd190 }, 8 },
    { "clr.l (a0) fast    ", 1, { 0x4290 }, 6 },
    { "move.l 1(a0),d0 mis", 2, { 0x2028, 1 }, 0 },
    { "movem.l (a0),d0-d3 ", 2, { 0x4cd0, 0x000f }, 26 },
    { "movem.l d0-d3,(a0) ", 2, { 0x48d0, 0x000f }, 18 },
    { "move.l (a1),d0 chip", 1, { 0x2011 }, 0 },
    { "move.w (a1),d0 chip", 1, { 0x3011 }, 0 },
    { "move.l d0,(a1) chip", 1, { 0x2280 }, 0 },
    { "write chip+lsl #8  ", 2, { 0x2280, 0xe189 }, 0 },
    { "write chip+mulu.w  ", 2, { 0x2280, 0xc4c1 }, 0 },
};

static ULONG run (UWORD *code, UWORD *op, int words, int copies, int loops, ULONG *fast, ULONG *chip)
{
    UWORD *p = code;
    ULONG a, b, t;
    int i, j;

    for (i = 0; i < copies; i++)
	for (j = 0; j < words; j++)
	    *p++ = op[j];
    *p++ = 0x5387;			/* subq.l #1,d7 */
    *p   = 0x6600; p[1] = (UBYTE *) code - (UBYTE *) (p + 1);
    p[2] = 0x4e75;
    CacheClearU ();

    Disable ();
    while ((POS >> 8 & 0x1ff) != 20);
    a = POS;
    {
	register UWORD *c __asm ("a4") = code;
	register ULONG *r0 __asm ("a0") = fast, *r1 __asm ("a1") = chip, *r2 __asm ("a2") = fast + 16;
	register ULONG n __asm ("d7") = loops;

	__asm volatile ("moveq #1,d0; moveq #3,d1; moveq #2,d2; moveq #7,d3; moveq #100,d4; moveq #0,d5; jsr (a4)"
			: "+r" (c), "+r" (r0), "+r" (r1), "+r" (r2), "+r" (n)
			: : "d0", "d1", "d2", "d3", "d4", "d5", "a3", "cc", "memory");
    }
    b = POS;
    Enable ();
    t = ((b >> 8 & 0x1ff) - (a >> 8 & 0x1ff)) * 227 + (b & 255) - (a & 255);
    return t;
}

int main (int argc, char **argv)
{
    ULONG khz = argc > 1 ? atoi (argv[1]) : 14187, *fast, *chip;
    int   where, i, bad = 0;
    UWORD dma;
    BPTR  o = Open (argc > 2 ? argv[2] : "T:cputime.log", MODE_NEWFILE);

    fast = AllocMem (4096, MEMF_FAST | MEMF_CLEAR);
    chip = AllocMem (4096, MEMF_CHIP | MEMF_CLEAR);
    if (!fast || !chip || !o)
	return 20;
    for (where = 0; where < 3; where++) {
	/* 0: code in fast RAM, 1: in chip RAM, 2: the same without the cache */
	UWORD *code = (UWORD *) (where ? chip : fast) + 512;

	FPrintf (o, "code in %s RAM, cache %s\n", where ? "chip" : "fast", where == 2 ? "off" : "on");
	dma = *(volatile UWORD *) 0xdff002;
	*(volatile UWORD *) 0xdff096 = 0x01ff;
	if (where == 2)
	    CacheControl (0, CACRF_EnableI);
	for (i = 0; i < sizeof tests / sizeof *tests; i++) {
	    int   loops = tests[i].n > 2 || where ? 4 : 10;
	    ULONG t1, t2, c;

	    run (code, tests[i].op, tests[i].n, 10, loops, fast, chip);
	    t1 = run (code, tests[i].op, tests[i].n, 10, loops, fast, chip);
	    t2 = run (code, tests[i].op, tests[i].n, 30, loops, fast, chip);
	    c  = ((t2 - t1) * (khz * 100 / 3547) / (20 * loops) + 5) / 10;	/* tenths of a clock */
	    FPrintf (o, "%s %3ld.%ld", tests[i].name, c / 10, c % 10);
	    if (tests[i].expect && where == 0) {
		int d = (int) c - tests[i].expect * 10;

		FPrintf (o, "  (%ld)%s", tests[i].expect, d > 4 || d < -4 ? " *" : "");
	    }
	    FPrintf (o, "\n");
	}
	if (where == 2)
	    CacheControl (CACRF_EnableI, CACRF_EnableI);
	*(volatile UWORD *) 0xdff096 = 0x8000 | (dma & 0x1ff);
    }
    Close (o);
    return 0;
}
