/* gamebench: how much a program like a 3D game gets done while the chipset is busy.
 * Work is a texture mapper and the arithmetic of a chunky to planar routine.
 * m68k-amigaos-gcc -noixemul -m68020 -O2 -o gamebench gamebench.c */
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <exec/memory.h>
#include <hardware/custom.h>
#include <hardware/intbits.h>
#include <exec/interrupts.h>
#include <stdio.h>

static volatile struct Custom *const c = (void *) 0xdff000;
static volatile ULONG frames;
#define FRAMES 50
static UBYTE *tex, *chunky[2], *plane;
static UWORD *cop;
static ULONG blits;

static ULONG isr (void) { frames++; return 0; }

/* 256 pixels */
static void texmap (UBYTE *dst, UBYTE *t_)
{
    register UBYTE *d asm ("a0") = dst;
    register UBYTE *t asm ("a1") = t_;

    asm volatile (
	"moveq #0,d0; moveq #0,d1; move.l #0x01230045,d2; move.l #0x00670189,d3; moveq #63,d7\n"
	"1: .rept 4; add.l d2,d0; add.l d3,d1; move.w d1,d4; lsr.w #8,d4; move.l d0,d5; swap d5; lsl.w #8,d5; move.b d4,d5; and.l #0x3fff,d5;"
	" move.b (a1,d5.l),(a0)+; .endr\n"
	"dbf d7,1b" : "+a" (d) : "a" (t) : "d0", "d1", "d2", "d3", "d4", "d5", "d7", "cc", "memory");
}

/* 256 pixels, only one stage of it */
static void c2p (ULONG *src, ULONG *dst)
{
    register ULONG *s asm ("a0") = src;
    register ULONG *d asm ("a1") = dst;

    asm volatile (
	"move.l #0x0f0f0f0f,d6; move.l #0x00ff00ff,d5; moveq #31,d7\n"
	"1: move.l (a0)+,d0; move.l (a0)+,d1; move.l d1,d4; lsr.l #4,d4; eor.l d0,d4; and.l d6,d4; eor.l d4,d0; lsl.l #4,d4; eor.l d4,d1;"
	" move.l d1,d4; lsr.l #8,d4; eor.l d0,d4; and.l d5,d4; eor.l d4,d0; lsl.l #8,d4; eor.l d4,d1; move.l d0,(a1)+; move.l d1,(a1)+\n"
	"dbf d7,1b" : "+a" (s), "+a" (d) : : "d0", "d1", "d4", "d5", "d6", "d7", "cc", "memory");
}

static void blit (void)
{
    if (c->dmaconr & 0x4000)
	return;
    c->bltcon0 = 0x0fca;
    c->bltcon1 = 0;
    c->bltafwm = 0xffff;
    c->bltalwm = 0xffff;
    c->bltamod = 0;
    c->bltbmod = 0;
    c->bltcmod = 0;
    c->bltdmod = 0;
    c->bltapt = (APTR) (plane + 40000);
    c->bltbpt = (APTR) (plane + 40000);
    c->bltcpt = (APTR) (plane + 40000);
    c->bltdpt = (APTR) (plane + 40000);
    c->bltsize = (200 << 6) | 20;
    blits++;
}

/* The second part: a game which draws 320x200 pixels with the CPU and has them converted by
 * a chain of blits, each started by the interrupt of the one before, as with QBlit () */
static volatile int left;
static struct Task *me;
static ULONG sigmask;

static void next_blit (void)
{
    c->bltcon0 = 0x0dca;
    c->bltcon1 = 0;
    c->bltafwm = 0xffff;
    c->bltalwm = 0xffff;
    c->bltamod = 0;
    c->bltbmod = 0;
    c->bltdmod = 0;
    c->bltcdat = 0x0f0f;
    c->bltapt = (APTR) plane;
    c->bltbpt = (APTR) (plane + 32000);
    c->bltdpt = (APTR) (plane + 32000);
    c->bltsize = (800 << 6) | 20;
}

static ULONG blit_isr (void)
{
    c->intreq = 0x0040;
    if (left > 0) {
	if (--left)
	    next_blit ();
	else
	    Signal (me, sigmask);
    }
    return 0;
}

static ULONG game (int work, int chain, ULONG *worst)
{
    static struct Interrupt bi;
    struct Interrupt *old;
    int   sig = AllocSignal (-1), i;
    ULONG n = 0, start, last;

    me = FindTask (0);
    sigmask = 1 << sig;
    bi.is_Node.ln_Type = NT_INTERRUPT;
    bi.is_Code = (void *) blit_isr;
    c->intena = 0x0040;
    old = SetIntVector (INTB_BLIT, &bi);
    c->intreq = 0x0040;
    c->intena = 0x8040;
    c->dmacon = 0x8240;
    left  = 0;
    *worst = 0;
    start = last = frames;
    while (frames - start < 100) {
	for (i = 0; i < work; i++)
	    texmap (chunky[0], tex);
	if (n)
	    Wait (sigmask);	/* for the picture before */
	i = frames; while (frames == i) WaitTOF ();
	if (n > 1 && frames - last > *worst)
	    *worst = frames - last;
	last = frames;
	left = chain;
	next_blit ();
	n++;
    }
    Wait (sigmask);
    c->intena = 0x0040;
    SetIntVector (INTB_BLIT, old);
    FreeSignal (sig);
    return n;
}

static const char *const names[] = {
    "nothing", "Copper: colours all the time", "Copper: WAIT every 8 pixels", "Copper: one WAIT per line",
    "blitter", "blitter, nasty", "polls VHPOSR", "reads DMACONR each pass"
};

int main (int ac, char **av)
{
    static struct Interrupt in;
    ULONG fps[3], worst[3];
    ULONG result[2][8], nblits[2][8];
    int where, mode, i, l;
    UBYTE *codemem;
    UWORD *p;
    FILE *f;

    tex   = AllocMem (65536 + 8192, MEMF_ANY | MEMF_CLEAR);
    plane = AllocMem (100000, MEMF_CHIP | MEMF_CLEAR);
    cop   = AllocMem (120000, MEMF_CHIP | MEMF_CLEAR);
    chunky[0] = AllocMem (1024, MEMF_ANY);
    chunky[1] = AllocMem (1024, MEMF_CHIP);

    in.is_Node.ln_Type = NT_INTERRUPT;
    in.is_Code = (void *) isr;
    AddIntServer (INTB_VERTB, &in);
    Forbid ();
    LoadView (0); WaitTOF (); WaitTOF ();
    OwnBlitter (); WaitBlit ();

    for (where = 0; where < 2; where++)
	for (mode = 0; mode < 8; mode++) {
	    ULONG n = 0, end;

	    p = cop;
	    for (l = 0x2c; l < 0xfe; l++) {
		if (mode >= 1 && mode <= 3) {
		    *p++ = l << 8 | 0x07; *p++ = 0xfffe;
		}
		if (mode == 1)
		    for (i = 0; i < 52; i++) { *p++ = 0x180; *p++ = i * 0x23 + l; }
		if (mode == 2)
		    for (i = 0; i < 18; i++) { *p++ = l << 8 | (0x41 + 8 * i); *p++ = 0xfffe; *p++ = 0x180; *p++ = i * 0x23 + l; }
		if (mode == 3) { *p++ = 0x180; *p++ = l; }
	    }
	    *p++ = 0xffff; *p++ = 0xfffe;
	    c->cop1lc = (ULONG) cop;
	    c->dmacon = 0x0520;
	    c->dmacon = 0x8280 | (mode == 4 ? 0x40 : mode == 5 ? 0x440 : 0x40);
	    blits = 0;
	    i = frames; while (frames == i) ;
	    end = frames + FRAMES;
	    while (frames < end) {
		if (mode == 4 || mode == 5) blit ();
		texmap (chunky[where], tex);
		if (mode == 4 || mode == 5) blit ();
		c2p ((ULONG *) chunky[where], (ULONG *) (chunky[where] + 512));
		if (mode == 6) for (i = 0; i < 64; i++) (void) c->vhposr;
		if (mode == 7) (void) c->dmaconr;
		n++;
	    }
	    result[where][mode] = n;
	    nblits[where][mode] = blits;
	    while (c->dmaconr & 0x4000) ;
	    c->dmacon = 0x0400;
	}

    c->cop1lc = (ULONG) cop;
    for (i = 0; i < 3; i++)
	fps[i] = game (250, i * 2 + 2, &worst[i]);

    DisownBlitter ();
    c->cop1lc = (ULONG) GfxBase->copinit;
    c->dmacon = 0x8020;
    LoadView (GfxBase->ActiView);
    Permit ();
    RemIntServer (INTB_VERTB, &in);
    f = fopen (ac > 1 ? av[1] : "gamebench.txt", "w");
    if (f) {
	fprintf (f, "passes of 256 pixels per frame     Fast RAM   blits  Chip RAM   blits\n");
	for (mode = 0; mode < 8; mode++)
	    fprintf (f, "%-32s %8ld.%ld %6ld %8ld.%ld %6ld\n", names[mode], result[0][mode] / FRAMES, result[0][mode] * 10 / FRAMES % 10,
		     nblits[0][mode], result[1][mode] / FRAMES, result[1][mode] * 10 / FRAMES % 10, nblits[1][mode]);
	fprintf (f, "\ngame, 320x200, converted by the blitter\n");
	for (i = 0; i < 3; i++)
	    fprintf (f, "%ld blits of 32000 bytes: %2ld pictures/s, longest %ld frames\n", i * 2L + 2, fps[i] / 2, worst[i]);
	fclose (f);
    }
    return 0;
}
