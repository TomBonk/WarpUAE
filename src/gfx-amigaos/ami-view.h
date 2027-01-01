/*
 * Puts a picture of any size on a display of any size. Knows nothing about the
 * system, see ami-view.c.
 */
#ifndef EUAE_AMI_VIEW_H
#define EUAE_AMI_VIEW_H

enum { VIEW_NONE, VIEW_INTEGER, VIEW_FIT, VIEW_STRETCH };

/* Scanlines, lightest first. Hard: the lower part of each line is darker.
 * Blended: it is a mix of the line and the one below, darker too. */
enum { SCAN_OFF, SCAN_25, SCAN_50, SCAN_75, SCAN_BLENDLIGHT, SCAN_BLEND, SCAN_BLENDSTRONG };

struct view {
    int sw, sh;			/* size of the picture */
    int x, y, w, h;		/* where it is on the display */
    int scaled;
    uae_u32 *buf;		/* w * h pixels as shown on the display */
    uae_u32 *tmp;		/* one line of the picture */
    uae_u16 *xmap;		/* column of the picture for each of the display */
    /* smooth only */
    uae_u8  *xmix;		/* how much of the next column is in it, of 256 */
    uae_u32 *line[2];		/* two scaled lines */
    /* scanlines only */
    int scan;			/* SCAN_xxx */
    int scan_rows;		/* lines of the picture for one line of the Amiga */
    int lace;			/* set by the caller: every line of the picture counts */
    uae_u32 *below;		/* the line below, of the picture */
    uae_u32 *dark;		/* the dark part of a line, of the picture */
    int osd_w, osd_h;		/* set by the caller: the status line, bottom right, 0 if none */
};

/* Has to return line y as ARGB32, in tmp or elsewhere. */
typedef const uae_u32 *(*view_line_func) (int y, uae_u32 *tmp);
/* Has to put w * h pixels on the display. */
typedef void (*view_put_func) (const uae_u32 *pixels, int rowbytes, int x, int y, int w, int h);

/* "960x540" to w and h, 0 if it is not a size */
extern int  view_parse_size (const char *s, int *w, int *h);
extern int  view_setup (struct view *v, int sw, int sh, int px, int py, int tw, int th, int mode, int smooth, int buffered);
extern void view_free  (struct view *v);
/* "off", "25", "50", "75", "blendlight", "blend", "blendstrong" to SCAN_xxx, -1 if unknown */
extern int  view_parse_scan (const char *s);
/* After view_setup() with buffered set. rows: lines of the picture for one line of the Amiga.
 * 0 if the picture is not enlarged in whole steps of at least 2, then there are no scanlines. */
extern int  view_set_scan (struct view *v, int scan, int rows);
extern void view_show  (struct view *v, int first, int last, view_line_func line, view_put_func put);

/* ami-png.c */
extern int write_png (const char *name, int w, int h, int double_x, int double_y, view_line_func line);

/* ami-rtg.c: the display of the emulated graphics card */
#define RTG_MAXLINES 2048
extern int  rtg_on;
extern int  rtg_changed;	/* another mode, or switched on or off */
extern int  rtg_width, rtg_height;
extern const uae_u32 *rtg_line (int y, uae_u32 *tmp);
extern void rtg_redraw (void);
extern void rtg_flush (struct view *v, view_put_func put);
#endif
