/*
 * Port debugging: every TRACE_STEP frames log the state of the emulated
 * machine and check sums of chip RAM and of the display buffer. Runs are
 * close to repeatable with cpu_speed=real: compare the pace and the gfx sums
 * with a reference run. Also dumps the display buffer a few times.
 */
#ifdef UAE_TRACE
/* These have no include guards: include custom.h, include/memory.h and
 * newcpu.h first. */
#include "crc32.h"

#ifndef TRACE_DIR
# define TRACE_DIR ""
#endif
#ifndef TRACE_STEP
# define TRACE_STEP 250
#endif

static unsigned int trace_frame;

static void trace_dump (const uae_u32 *p, int width, int height)
{
    char name[64];
    FILE *f;
    int x, y;
    unsigned char *row = malloc (width * 3);

    sprintf (name, TRACE_DIR "f%u.ppm", trace_frame);
    f = fopen (name, "wb");
    if (f && row) {
	fprintf (f, "P6 %d %d 255\n", width, height);
	for (y = 0; y < height; y++) {
	    for (x = 0; x < width; x++, p++) {
		row[x * 3]     = *p >> 16;
		row[x * 3 + 1] = *p >> 8;
		row[x * 3 + 2] = *p;
	    }
	    fwrite (row, 3, width, f);
	}
    }
    if (f)
	fclose (f);
    free (row);
}

/* Returns true when a line was logged */
static int trace_tick (void)
{
    trace_frame++;
    if (trace_frame % TRACE_STEP)
	return 0;
    write_log ("T %u pc=%08x sr=%d dma=%04x ena=%04x req=%04x chip=%08x gfx=%08x\n",
	       trace_frame, (unsigned int) m68k_getpc (&regs), regs.intmask,
	       dmacon, intena, intreq,
	       get_crc32 (chipmemory, allocated_chipmem),
	       get_crc32 (gfxvidinfo.bufmem, gfxvidinfo.rowbytes * (gfxvidinfo.height - 20)));
#ifdef UAE_TRACE_DUMP
    if (gfxvidinfo.pixbytes == 4 && (trace_frame == 300 || trace_frame == 600 || trace_frame == 1500))
	trace_dump ((const uae_u32 *) gfxvidinfo.bufmem, gfxvidinfo.width, gfxvidinfo.height);
#endif
    return 1;
}
#endif
