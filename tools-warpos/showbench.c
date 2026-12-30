/* showbench: a picture like that of a game, for profiling the chipset emulation.
 * 320x200 in 8 bitplanes, FMODE 3; argument: every how many frames it changes */
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <exec/memory.h>
#include <hardware/custom.h>
#include <stdlib.h>
static volatile struct Custom *const c = (void *) 0xdff000;
static int vp (void) { return (*(volatile ULONG *) 0xdff004 >> 8) & 0x1ff; }
int main (int ac, char **av)
{
    UBYTE *b[2];
    UWORD *cop[2], *p;
    ULONG r = 1;
    int k, i, n = 0, every = ac > 1 ? atoi (av[1]) : 3;

    for (k = 0; k < 2; k++) {
	b[k]   = (UBYTE *) (((ULONG) AllocMem (64064, MEMF_CHIP | MEMF_CLEAR) + 63) & ~63);
	cop[k] = p = AllocMem (400, MEMF_CHIP | MEMF_CLEAR);
	for (i = 0; i < 16000; i++) { r = r * 1103515245 + 12345; ((ULONG *) b[k])[i] = (i & 7) ? ((ULONG *) b[k])[i - 1] : r; }
#define M(a, d) (*p++ = (a), *p++ = (d))
	M (0x1fc, 3); M (0x100, 0x0211); M (0x102, 0); M (0x104, 0x24); M (0x106, 0x0c00); M (0x10c, 0x11);
	M (0x8e, 0x2c81); M (0x90, 0xf4c1); M (0x92, 0x38); M (0x94, 0xa0); M (0x108, 0); M (0x10a, 0);
	for (i = 0; i < 8; i++) {
	    M (0xe0 + 4 * i, (ULONG) (b[k] + 8000 * i) >> 16); M (0xe2 + 4 * i, (ULONG) (b[k] + 8000 * i) & 0xffff);
	}
	M (0xffff, 0xfffe);
    }
    LoadView (0); WaitTOF (); WaitTOF ();
    Forbid ();
    c->cop1lc = (ULONG) cop[0];
    c->dmacon = 0x0020; c->dmacon = 0x8380;
    for (i = 0; i < 8; i++) {
	c->bplcon3 = i << 13; for (k = 0; k < 32; k++) c->color[k] = (i * 32 + k) * 0x35;
    }
    for (;;) {
	while (vp () != 300) ;
	while (vp () == 300) ;
	if (++n % every == 0) c->cop1lc = (ULONG) cop[n / every & 1];
    }
}
