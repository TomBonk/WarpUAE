/*
 * E-UAE - The portable Amiga emulator
 *
 * Scaling of the picture. Either each pixel of the display shows one of the
 * picture, or (smooth) those which lie on the border of two pixels get a mix of
 * them, so all pixels of the picture have the same size and stay sharp.
 */

#include "sysconfig.h"
#include "sysdeps.h"
#include <ctype.h>

#include "ami-view.h"

#ifdef __WARPOS__
/* WritePixelArray() reads the buffer with the 68k: no libnix heap */
# include <exec/memory.h>
# include <powerpc/powerpc.h>
# include <powerpc/powerpc_protos.h>
# define ALLOC(n) AllocVecPPC (n, MEMF_PUBLIC | MEMF_CLEAR, 32)
# define FREE(p)  FreeVecPPC (p)
#else
# define ALLOC(n) calloc (n, 1)
# define FREE(p)  free (p)
#endif

void view_free (struct view *v)
{
    if (v->buf)
	FREE (v->buf);
    free (v->tmp);
    free (v->xmap);
    free (v->xmix);
    free (v->line[0]);
    free (v->line[1]);
    free (v->below);
    free (v->dark);
    memset (v, 0, sizeof *v);
}

int view_parse_scan (const char *s)
{
    static const struct { const char *name; int scan; } words[] = {
	{ "", SCAN_OFF }, { "off", SCAN_OFF }, { "0", SCAN_OFF },
	{ "25", SCAN_25 }, { "hard25", SCAN_25 }, { "50", SCAN_50 }, { "hard50", SCAN_50 },
	{ "75", SCAN_75 }, { "hard75", SCAN_75 }, { "blendlight", SCAN_BLENDLIGHT },
	{ "blend", SCAN_BLEND }, { "blendstrong", SCAN_BLENDSTRONG }
    };
    unsigned int i, n;

    for (i = 0; i < sizeof words / sizeof *words; i++) {
	for (n = 0; s[n] && words[i].name[n] && tolower ((unsigned char) s[n]) == words[i].name[n]; n++)
	    ;
	if (!s[n] && !words[i].name[n])
	    return words[i].scan;
    }
    return -1;
}

int view_set_scan (struct view *v, int scan, int rows)
{
    v->scan = SCAN_OFF;
    if (scan <= SCAN_OFF || scan > SCAN_BLENDSTRONG)
	return 0;
    if (!v->buf || v->xmix || rows < 1 || v->sh % rows || v->h % (v->sh / rows) || v->h / (v->sh / rows) < 2)
	return 0;
    v->below = malloc (v->sw * 4);
    v->dark  = malloc (v->sw * 4);
    if (!v->below || !v->dark)
	return 0;
    v->scan      = scan;
    v->scan_rows = rows;
    v->scaled    = 1;	/* it has to go through view_show() */
    return 1;
}

/* f of 256 of each colour, rounded down */
STATIC_INLINE uae_u32 dim (uae_u32 c, unsigned int f)
{
    return ((((c & 0xff00ff) * f) >> 8) & 0xff00ff) | ((((c & 0x00ff00) * f) >> 8) & 0x00ff00);
}

int view_parse_size (const char *s, int *w, int *h)
{
    char *end;
    long x, y;

    x = strtol (s, &end, 10);
    if (end == s || (*end != 'x' && *end != 'X'))
	return 0;
    s = end + 1;
    y = strtol (s, &end, 10);
    if (end == s || *end || x < 320 || y < 200 || x > 8192 || y > 8192)
	return 0;
    *w = x;
    *h = y;
    return 1;
}

/* Pixel i of the display covers i * from / to up to (i + 1) * from / to of the
 * picture. Which part of it, in 1/256, belongs to the second pixel? */
static int mix_of_next (int i, int from, int to)
{
    int s    = i * from / to;
    int over = (i + 1) * from - (s + 1) * to;	/* in 1/to pixels */

    if (over <= 0 || s + 1 >= from)
	return 0;
    if (from > to)
	return over >= to ? 128 : over * 128 / to;
    return over * 256 / from > 255 ? 255 : over * 256 / from;
}

STATIC_INLINE uae_u32 mix (uae_u32 a, uae_u32 b, unsigned int f)
{
    uae_u32 rb, g;

    if (a == b)
	return a;
    rb = ((a & 0xff00ff) * (256 - f) + (b & 0xff00ff) * f) >> 8;
    g  = ((a & 0x00ff00) * (256 - f) + (b & 0x00ff00) * f) >> 8;
    return (rb & 0xff00ff) | (g & 0x00ff00);
}

/*
 * sw, sh   size of the picture
 * px, py   shape of its pixels: 2,1 are twice as wide as high (lores with
 *          doubled lines), 1,2 are twice as high as wide
 * tw, th   size of the display
 * buffered view_show() is used even if there is nothing to scale
 */
int view_setup (struct view *v, int sw, int sh, int px, int py, int tw, int th, int mode, int smooth, int buffered)
{
    int bw = sw * px, bh = sh * py;	/* size with square pixels */
    int w = sw, h = sh, i;

    view_free (v);
    if (sw < 1 || sh < 1 || tw < 1 || th < 1 || tw > 8192 || th > 8192)
	return 0;

    if (mode == VIEW_INTEGER) {
	int n = tw / bw < th / bh ? tw / bw : th / bh;
	w = bw * n;
	h = bh * n;
	if (n == 0)
	    mode = VIEW_NONE;
    }
    if (mode == VIEW_NONE) {
	w = sw;
	h = sh;
	if (w > tw || h > th)
	    mode = VIEW_FIT;
    }
    if (mode == VIEW_FIT) {
	w = tw;
	h = (bh * tw + bw / 2) / bw;
	if (h > th) {
	    h = th;
	    w = (bw * th + bh / 2) / bh;
	}
	if (w < 1) w = 1;
	if (h < 1) h = 1;
    } else if (mode == VIEW_STRETCH) {
	w = tw;
	h = th;
    }

    v->sw = sw;
    v->sh = sh;
    v->w  = w;
    v->h  = h;
    v->x  = (tw - w) / 2;
    v->y  = (th - h) / 2;
    v->scaled = w != sw || h != sh;
    if (!v->scaled && !buffered)
	return 1;

    v->buf  = ALLOC (w * h * 4);
    v->tmp  = malloc (sw * 4);
    v->xmap = malloc (w * sizeof (uae_u16));
    if (!v->buf || !v->tmp || !v->xmap) {
	view_free (v);
	return 0;
    }
    for (i = 0; i < w; i++)
	v->xmap[i] = i * sw / w;

    if (smooth && (w % sw || h % sh)) {
	v->xmix    = malloc (w);
	v->line[0] = malloc (w * 4);
	v->line[1] = malloc (w * 4);
	if (!v->xmix || !v->line[0] || !v->line[1]) {
	    view_free (v);
	    return 0;
	}
	for (i = 0; i < w; i++)
	    v->xmix[i] = mix_of_next (i, sw, w);
    }
    return 1;
}

static void scale_line (const struct view *v, uae_u32 *d, const uae_u32 *s)
{
    const uae_u16 *xmap = v->xmap;
    int n = v->w;

    if (n == v->sw)
	memcpy (d, s, n * 4);
    else if (n == v->sw * 2) {
	for (; n > 0; n -= 2, d += 2)
	    d[0] = d[1] = *s++;
    } else {
	for (; n >= 4; n -= 4, d += 4, xmap += 4) {
	    d[0] = s[xmap[0]];
	    d[1] = s[xmap[1]];
	    d[2] = s[xmap[2]];
	    d[3] = s[xmap[3]];
	}
	while (n-- > 0)
	    *d++ = s[*xmap++];
    }
}

static void smooth_line (const struct view *v, uae_u32 *d, const uae_u32 *s)
{
    const uae_u16 *xmap = v->xmap;
    const uae_u8  *xmix = v->xmix;
    int i;

    for (i = 0; i < v->w; i++) {
	const uae_u32 *p = s + xmap[i];
	unsigned int f = xmix[i];
	d[i] = f ? mix (p[0], p[1], f) : p[0];
    }
}

static void show_smooth (struct view *v, int first, int last, view_line_func line, view_put_func put)
{
    int y0 = first * v->h / v->sh;
    int y1 = ((last + 1) * v->h + v->sh - 1) / v->sh - 1;
    int have[2] = { -1, -1 }, y, i;
    uae_u32 *d;

    if (v->h < v->sh && y0 > 0)
	y0--;
    if (y1 >= v->h)
	y1 = v->h - 1;
    if (y0 > y1)
	return;
    d = v->buf + y0 * v->w;
    for (y = y0; y <= y1; y++, d += v->w) {
	int sy = y * v->sh / v->h;
	unsigned int f = mix_of_next (y, v->sh, v->h);

	for (i = sy; i <= sy + (f != 0); i++)
	    if (have[i & 1] != i) {
		smooth_line (v, v->line[i & 1], line (i, v->tmp));
		have[i & 1] = i;
	    }
	if (!f)
	    memcpy (d, v->line[sy & 1], v->w * 4);
	else {
	    const uae_u32 *a = v->line[sy & 1], *b = v->line[(sy + 1) & 1];
	    for (i = 0; i < v->w; i++)
		d[i] = mix (a[i], b[i], f);
	}
    }
    put (v->buf + y0 * v->w, v->w * 4, v->x, v->y + y0, v->w, y1 - y0 + 1);
}

/* The status line is drawn row by row into the picture, so taking one row for
 * each line of the Amiga would lose half of it: that corner is only enlarged. */
static void show_corner (struct view *v, int l, int rows, int orows, view_line_func line)
{
    uae_u32 *d = v->buf + l * orows * v->w;
    const uae_u32 *s = 0;
    int x0 = v->osd_w < v->sw ? (v->sw - v->osd_w) * v->w / v->sw : 0;
    int x, k, done = -1;

    for (k = 0; k < orows; k++, d += v->w) {
	int sy = l * rows + k * rows / orows;
	if (sy < v->sh - v->osd_h)
	    continue;
	if (sy != done) {
	    s = line (sy, v->tmp);
	    done = sy;
	}
	for (x = x0; x < v->w; x++)
	    d[x] = s[x * v->sw / v->w];
    }
}

/* The upper half of each Amiga line is the line, the rest is darker. With interlace every line
 * of the picture is a line of its own. */
static void show_scan (struct view *v, int first, int last, view_line_func line, view_put_func put)
{
    static const unsigned int bright[] = { 256, 192, 128, 64, 96, 64, 32 };	/* of 256, SCAN_xxx */
    int rows  = v->lace && !(v->h % v->sh) && v->h / v->sh >= 2 ? 1 : v->scan_rows;
    int lines = v->sh / rows, orows = v->h / lines, normal = orows >> 1;
    int blend = v->scan >= SCAN_BLENDLIGHT;
    unsigned int f = bright[v->scan];
    int l0 = first / rows, l1 = last / rows, l, x, k;
    uae_u32 *d;

    if (blend && l0 > 0)
	l0--;		/* it has a part of line l0 in it */
    if (l1 >= lines)
	l1 = lines - 1;
    if (l0 > l1)
	return;

    d = v->buf + l0 * orows * v->w;
    for (l = l0; l <= l1; l++) {
	const uae_u32 *a = line (l * rows, v->tmp);

	scale_line (v, d, a);
	for (k = 1, d += v->w; k < normal; k++, d += v->w)
	    memcpy (d, d - v->w, v->w * 4);
	if (blend) {
	    /* the halves of the two colours, so their sum can not spill over */
	    const uae_u32 *b = l + 1 < lines ? line ((l + 1) * rows, v->below) : a;
	    for (x = 0; x < v->sw; x++)
		v->dark[x] = dim (a[x], f) + dim (b[x], f);
	} else
	    for (x = 0; x < v->sw; x++)
		v->dark[x] = dim (a[x], f);
	scale_line (v, d, v->dark);
	for (k = normal + 1, d += v->w; k < orows; k++, d += v->w)
	    memcpy (d, d - v->w, v->w * 4);
	if (v->osd_h > 0 && (l + 1) * rows > v->sh - v->osd_h)
	    show_corner (v, l, rows, orows, line);
    }
    put (v->buf + l0 * orows * v->w, v->w * 4, v->x, v->y + l0 * orows, v->w, (l1 - l0 + 1) * orows);
}

/* Lines first to last of the picture have changed */
void view_show (struct view *v, int first, int last, view_line_func line, view_put_func put)
{
    int y, y0, y1, done = -1;
    uae_u32 *d;

    if (!v->buf)
	return;
    if (first < 0)
	first = 0;
    if (last >= v->sh)
	last = v->sh - 1;
    if (first > last)
	return;
    if (v->scan) {
	show_scan (v, first, last, line, put);
	return;
    }
    if (v->xmix) {
	show_smooth (v, first, last, line, put);
	return;
    }

    /* Line y of the display shows line y * sh / h of the picture */
    y0 = (first * v->h + v->sh - 1) / v->sh;
    y1 = ((last + 1) * v->h + v->sh - 1) / v->sh - 1;
    if (y0 > y1)
	return;	/* lines which are left out */

    d = v->buf + y0 * v->w;
    for (y = y0; y <= y1; y++, d += v->w) {
	int sy = y * v->sh / v->h;

	if (sy == done)
	    memcpy (d, d - v->w, v->w * 4);
	else if (v->w == v->sw) {
	    const uae_u32 *s = line (sy, d);
	    if (s != d)
		memcpy (d, s, v->w * 4);
	} else
	    scale_line (v, d, line (sy, v->tmp));
	done = sy;
    }
    put (v->buf + y0 * v->w, v->w * 4, v->x, v->y + y0, v->w, y1 - y0 + 1);
}
