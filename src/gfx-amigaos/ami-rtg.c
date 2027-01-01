/*
 * E-UAE - The portable Amiga emulator
 *
 * Display of the emulated graphics card (Picasso96, uaegfx.card)
 *
 * There is no second copy of the screen: picasso96.c only tells which lines
 * have changed. Once per frame these are converted from the memory of the card
 * to ARGB32, whatever format the emulated Amiga uses.
 */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "memory.h"
#include "picasso96.h"
#include "ami-view.h"

#ifdef PICASSO96

int rtg_on, rtg_changed;
int rtg_width, rtg_height;

static uae_u8  dirty[RTG_MAXLINES];
static int     any_dirty;
static uae_u32 palette[256];

static const struct { short w, h; } sizes[] = {
    {  320,  200 }, {  320,  240 }, {  640,  400 }, {  640,  480 }, {  720,  576 },
    {  800,  600 }, { 1024,  576 }, { 1024,  768 }, { 1152,  864 }, { 1280,  720 },
    { 1280,  800 }, { 1280, 1024 }, { 1366,  768 }, { 1600,  900 }, { 1680, 1050 },
    { 1920, 1080 }, { 1920, 1200 }
};

void DX_Invalidate (int first, int last)
{
    if (first < 0)
	first = 0;
    if (last >= RTG_MAXLINES)
	last = RTG_MAXLINES - 1;
    if (first <= last) {
	any_dirty = 1;
	memset (dirty + first, 1, last - first + 1);
    }
}

void rtg_redraw (void)
{
    DX_Invalidate (0, RTG_MAXLINES - 1);
}

int DX_BitsPerCannon (void)
{
    return 8;
}

int DX_Fill (int dstx, int dsty, int width, int height, uae_u32 color, RGBFTYPE rgbtype)
{
    return 0;	/* see DX_Invalidate() */
}

int DX_Blit (int srcx, int srcy, int dstx, int dsty, int width, int height, BLIT_OPCODE opcode)
{
    return 0;
}

uae_u8 *gfx_lock_picasso (void)
{
    return 0;
}

void gfx_unlock_picasso (void)
{
}

void DX_SetPalette (int start, int count)
{
    int i;

    for (i = start; i < start + count && i < 256; i++)
	palette[i] = (picasso96_state.CLUT[i].Red << 16)
		   | (picasso96_state.CLUT[i].Green << 8)
		   |  picasso96_state.CLUT[i].Blue;
    if (picasso96_state.RGBFormat == RGBFB_CLUT)
	rtg_redraw ();
}

void DX_SetPalette_vsync (void)
{
}

int DX_FillResolutions (uae_u16 *ppixel_format)
{
    static const char bytes[] = { 1, 2, 4 };
    unsigned int i, j;
    int n = 0;

    for (i = 0; i < sizeof sizes / sizeof *sizes; i++)
	for (j = 0; j < sizeof bytes && n < MAX_PICASSO_MODES; j++, n++) {
	    DisplayModes[n].res.width  = sizes[i].w;
	    DisplayModes[n].res.height = sizes[i].h;
	    DisplayModes[n].depth      = bytes[j];
	    DisplayModes[n].refresh    = 50;
	}
    *ppixel_format = RGBFF_CLUT | RGBFF_R5G6B5 | RGBFF_R5G5B5
		   | RGBFF_B8G8R8A8;	/* the "PC" formats would only fill the list of modes */

    /* No copy which picasso96.c would have to update */
    picasso_vidinfo.extra_mem = 0;
    picasso_vidinfo.rgbformat = RGBFB_NONE;
    return n;
}

void gfx_set_picasso_modeinfo (int w, int h, int depth, int rgbfmt)
{
    picasso_vidinfo.width  = w;
    picasso_vidinfo.height = h;
    picasso_vidinfo.depth  = depth;
    if (w != rtg_width || h != rtg_height) {
	rtg_width   = w;
	rtg_height  = h < RTG_MAXLINES ? h : RTG_MAXLINES;
	rtg_changed = 1;
	write_log ("RTG: %d x %d, %d bits\n", w, h, depth);
    }
    rtg_redraw ();
}

void gfx_set_picasso_state (int on)
{
    if (on == rtg_on)
	return;
    rtg_on      = on;
    rtg_changed = 1;
    rtg_redraw ();
    write_log ("RTG: %s\n", on ? "on" : "off");
}

/* One line of the screen as ARGB32 */
const uae_u32 *rtg_line (int y, uae_u32 *tmp)
{
    const struct picasso96_state_struct *p = &picasso96_state;
    int     n   = rtg_width, i;
    int     bpp = p->BytesPerPixel;
    uae_s32 off = p->Address - gfxmem_start
		+ (y + p->YOffset) * p->BytesPerRow + p->XOffset * bpp;
    const uae_u8 *s = gfxmemory + off;

    if (!p->Address || !bpp || off < 0 || off + n * bpp > (uae_s32) allocated_gfxmem) {
	memset (tmp, 0, n * 4);
	return tmp;
    }

    switch (p->RGBFormat) {
	case RGBFB_CLUT:
	    for (i = 0; i < n; i++)
		tmp[i] = palette[s[i]];
	    break;
	case RGBFB_R5G6B5:
	    for (i = 0; i < n; i++, s += 2) {
		uae_u32 c = (s[0] << 8) | s[1];
		tmp[i] = ((c & 0xf800) << 8) | ((c & 0xe000) << 3)
		       | ((c & 0x07e0) << 5) | ((c & 0x0600) >> 1)
		       | ((c & 0x001f) << 3) | ((c & 0x001c) >> 2);
	    }
	    break;
	case RGBFB_R5G6B5PC:
	    for (i = 0; i < n; i++, s += 2) {
		uae_u32 c = (s[1] << 8) | s[0];
		tmp[i] = ((c & 0xf800) << 8) | ((c & 0xe000) << 3)
		       | ((c & 0x07e0) << 5) | ((c & 0x0600) >> 1)
		       | ((c & 0x001f) << 3) | ((c & 0x001c) >> 2);
	    }
	    break;
	case RGBFB_R5G5B5:
	    for (i = 0; i < n; i++, s += 2) {
		uae_u32 c = (s[0] << 8) | s[1];
		tmp[i] = ((c & 0x7c00) << 9) | ((c & 0x7000) << 4)
		       | ((c & 0x03e0) << 6) | ((c & 0x0380) << 1)
		       | ((c & 0x001f) << 3) | ((c & 0x001c) >> 2);
	    }
	    break;
	case RGBFB_R5G5B5PC:
	    for (i = 0; i < n; i++, s += 2) {
		uae_u32 c = (s[1] << 8) | s[0];
		tmp[i] = ((c & 0x7c00) << 9) | ((c & 0x7000) << 4)
		       | ((c & 0x03e0) << 6) | ((c & 0x0380) << 1)
		       | ((c & 0x001f) << 3) | ((c & 0x001c) >> 2);
	    }
	    break;
	case RGBFB_B8G8R8A8:
	    for (i = 0; i < n; i++, s += 4) {
#if defined __PPC__ && defined __GNUC__
		uae_u32 c;
		__asm__ ("lwbrx %0,0,%1" : "=r" (c) : "r" (s), "m" (*(const uae_u32 *) s));
		tmp[i] = c;
#else
		tmp[i] = (s[2] << 16) | (s[1] << 8) | s[0];
#endif
	    }
	    break;
	default:
	    memset (tmp, 0, n * 4);
	    break;
    }
    return tmp;
}

/* Show what has changed. Each call of put() is slow, so ranges which are close
 * to each other are joined. */
#define GAP 48

void rtg_flush (struct view *v, view_put_func put)
{
    int first = -1, last = 0, y;

    if (!any_dirty)
	return;
    for (y = 0; y < rtg_height; y++) {
	if (!dirty[y])
	    continue;
	if (first >= 0 && y - last > GAP) {
	    view_show (v, first, last, rtg_line, put);
	    first = -1;
	}
	if (first < 0)
	    first = y;
	last = y;
    }
    if (first >= 0)
	view_show (v, first, last, rtg_line, put);
    memset (dirty, 0, sizeof dirty);
    any_dirty = 0;
}

#endif /* PICASSO96 */
