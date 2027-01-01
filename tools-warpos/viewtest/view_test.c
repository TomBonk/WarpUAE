/*
 * Host test of the plain C part of the screen code (ami-view.c).
 * Run with tools-warpos/viewtest/run.sh. Nothing here needs an Amiga.
 */
#include "sysconfig.h"
#include "sysdeps.h"
#include "ami-view.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf ("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static void size_is (const char *s, int w, int h)
{
    int x = -1, y = -1;

    if (!view_parse_size (s, &x, &y) || x != w || y != h) {
	printf ("FAIL size '%s' gave %d x %d\n", s, x, y);
	fails++;
    }
}

static void not_a_size (const char *s)
{
    int x = -1, y = -1;

    if (view_parse_size (s, &x, &y) || x != -1 || y != -1) {
	printf ("FAIL '%s' was taken as a size\n", s);
	fails++;
    }
}

/* Scanlines: the display against the same thing worked out pixel by pixel */
static uae_u32 *pic, *screen;
static int pic_w, scr_w, scr_h, puts_done;

static const uae_u32 *pic_line (int y, uae_u32 *tmp)
{
    return pic + y * pic_w;
}

static void scr_put (const uae_u32 *p, int rowbytes, int x, int y, int w, int h)
{
    int i;

    puts_done++;
    CHECK (x >= 0 && y >= 0 && x + w <= scr_w && y + h <= scr_h);
    for (i = 0; i < h; i++)
	memcpy (screen + (y + i) * scr_w + x, p + i * (rowbytes / 4), w * 4);
}

static uae_u32 channels (uae_u32 c, int f, int d)
{
    return (((c >> 16 & 255) * f / d) << 16) | (((c >> 8 & 255) * f / d) << 8) | ((c & 255) * f / d);
}

static int osd_w, osd_h;	/* the status line of the cases below */

static int scan_wrong (const struct view *v, int rows)
{
    static const int pct[] = { 0, 25, 50, 75, 25, 50, 75 };
    int lines = v->sh / rows, orows = v->h / lines, x, y, bad = 0;

    for (y = 0; y < v->h; y++)
	for (x = 0; x < v->w; x++) {
	    int l = y / orows, col = x * v->sw / v->w, keep = 100 - pct[v->scan];
	    uae_u32 a = pic[l * rows * pic_w + col] & 0xffffff, want = a;

	    int sy = y * v->sh / v->h;

	    if (sy >= v->sh - osd_h && col >= v->sw - osd_w)
		want = pic[sy * pic_w + col] & 0xffffff;	/* every row of it, not dimmed */
	    else if (y % orows >= orows / 2) {
		if (v->scan >= SCAN_BLENDLIGHT) {
		    uae_u32 b = l + 1 < lines ? pic[(l + 1) * rows * pic_w + col] & 0xffffff : a;
		    want = channels (a, keep, 200) + channels (b, keep, 200);
		} else
		    want = channels (a, keep, 100);
	    }
	    bad += (screen[(v->y + y) * scr_w + v->x + x] & 0xffffff) != want;
	}
    return bad;
}

static void noise (uae_u32 *p, int n)
{
    static uae_u32 s = 1;

    while (n--) {
	s ^= s << 13;
	s ^= s >> 17;
	s ^= s << 5;
	*p++ = s;
    }
}

/* sw x sh picture, rows lines of it per Amiga line, on a tw x th screen */
static void scan_case (int sw, int sh, int rows, int tw, int th, int lace)
{
    struct view v;
    int scan, i, y, step;

    pic_w = sw;
    scr_w = tw;
    scr_h = th;
    pic    = malloc (sw * sh * 4);
    screen = malloc (tw * th * 4);
    for (scan = SCAN_25; scan <= SCAN_BLENDSTRONG; scan++) {
	memset (&v, 0, sizeof v);
	noise (pic, sw * sh);
	CHECK (view_setup (&v, sw, sh, 1, 1, tw, th, VIEW_INTEGER, 0, 1));
	CHECK (view_set_scan (&v, scan, rows));
	v.lace = lace;
	v.osd_w = osd_w;
	v.osd_h = osd_h;
	view_show (&v, 0, sh - 1, pic_line, scr_put);
	CHECK (scan_wrong (&v, lace ? 1 : rows) == 0);
	/* a few changed lines at a time must give the same as all at once */
	for (i = 0; i < 40; i++) {
	    y    = (i * 97) % sh;
	    step = 1 + i % 5;
	    if (y + step > sh)
		step = sh - y;
	    noise (pic + y * sw, sw * step);
	    view_show (&v, y, y + step - 1, pic_line, scr_put);
	}
	noise (pic + (sh - 1) * sw, sw);
	view_show (&v, sh - 1, sh - 1, pic_line, scr_put);
	CHECK (scan_wrong (&v, lace ? 1 : rows) == 0);
	view_free (&v);
    }
    free (pic);
    free (screen);
}

static void scan_tests (void)
{
    static const char *words[] = { "off", "25", "50", "75", "blendlight", "blend", "blendstrong" };
    struct view v;
    int i;

    for (i = 0; i < 7; i++)
	CHECK (view_parse_scan (words[i]) == i);
    CHECK (view_parse_scan ("") == SCAN_OFF && view_parse_scan ("0") == SCAN_OFF);
    CHECK (view_parse_scan ("Hard50") == SCAN_50 && view_parse_scan ("BlendStrong") == SCAN_BLENDSTRONG);
    CHECK (view_parse_scan ("5") == -1 && view_parse_scan ("blends") == -1 && view_parse_scan ("offf") == -1);

    scan_case (720, 540, 2, 1920, 1080, 0);	/* the A1200's 1920x1080 screen */
    scan_case (720, 540, 2, 1920, 1080, 1);	/* the same, interlaced */
    scan_case (720, 540, 2, 960, 540, 0);	/* not enlarged, every second line */
    scan_case (362, 270, 1, 1920, 1080, 0);	/* no line doubling, four rows a line */
    scan_case (360, 200, 1, 1280, 720, 0);	/* three rows a line */
    osd_w = 299;
    osd_h = 11;				/* with the status line, as drawing.c sizes it */
    scan_case (720, 540, 2, 1920, 1080, 0);
    scan_case (720, 540, 2, 1920, 1080, 1);
    scan_case (362, 270, 1, 1920, 1080, 0);
    scan_case (200, 200, 1, 1280, 720, 0);	/* narrower than the status line */
    osd_w = osd_h = 0;

    /* where there can be none */
    memset (&v, 0, sizeof v);
    CHECK (view_setup (&v, 720, 568, 1, 1, 1920, 1080, VIEW_INTEGER, 0, 1));
    CHECK (!view_set_scan (&v, SCAN_50, 1));	/* 1:1, one row a line */
    CHECK (!view_set_scan (&v, SCAN_OFF, 2));
    CHECK (view_setup (&v, 720, 568, 1, 1, 1920, 1080, VIEW_FIT, 0, 1));
    CHECK (!view_set_scan (&v, SCAN_50, 2));	/* not a whole step */
    view_free (&v);
}

int main (void)
{
    static const char *bad[] = { "", "960", "960x", "x540", "960x540x16", "960x540 ", "a x b",
				 "319x540", "960x199", "9000x540", "960*540", "-960x540" };
    struct view v;
    unsigned int i;

    size_is ("960x540", 960, 540);
    size_is ("1920X1080", 1920, 1080);
    size_is ("320x200", 320, 200);
    for (i = 0; i < sizeof bad / sizeof *bad; i++)
	not_a_size (bad[i]);

    /* What WarpUAE's own scaler would do with a hires, line doubled picture */
    memset (&v, 0, sizeof v);
    CHECK (view_setup (&v, 720, 540, 1, 1, 1920, 1080, VIEW_INTEGER, 0, 0));
    CHECK (v.w == 1440 && v.h == 1080 && v.x == 240 && v.y == 0 && v.scaled);
    CHECK (view_setup (&v, 720, 568, 1, 1, 1920, 1080, VIEW_INTEGER, 0, 0));
    CHECK (v.w == 720 && v.h == 568 && v.x == 600 && v.y == 256 && !v.scaled);
    CHECK (view_setup (&v, 720, 568, 1, 1, 1920, 1080, VIEW_FIT, 1, 0));
    printf ("fit 720x568 on 1920x1080: %d x %d at %d,%d\n", v.w, v.h, v.x, v.y);
    CHECK (view_setup (&v, 720, 540, 1, 1, 960, 540, VIEW_NONE, 0, 0));
    CHECK (v.w == 720 && v.h == 540 && v.x == 120 && v.y == 0 && !v.scaled);
    view_free (&v);

    scan_tests ();

    printf (fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
