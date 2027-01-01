/*
 * E-UAE - The portable Amiga emulator
 *
 * Screenshots: PNG, 24 bit
 */

#include "sysconfig.h"
#include "sysdeps.h"

#include <zlib.h>

#include "ami-view.h"

static void put32 (uae_u8 *p, uae_u32 v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

static int chunk (FILE *f, const char *name, const uae_u8 *data, uae_u32 len)
{
    uae_u8 head[8], tail[4];
    uLong crc;

    put32 (head, len);
    memcpy (head + 4, name, 4);
    crc = crc32 (0, head + 4, 4);
    if (len)
	crc = crc32 (crc, data, len);
    put32 (tail, crc);
    return fwrite (head, 1, 8, f) == 8 && fwrite (data, 1, len, f) == len
	&& fwrite (tail, 1, 4, f) == 4;
}

/* double_x, double_y: write each pixel or line twice, so it looks right */
int write_png (const char *name, int w, int h, int double_x, int double_y, view_line_func line)
{
    static const uae_u8 magic[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    int     ow  = w << double_x, oh = h << double_y, x, y, i, ok = 0;
    uLong   row = 1 + ow * 3, raw = row * oh, size = raw + raw / 500 + 1024;
    uae_u8 *in  = malloc (raw), *out = malloc (size), *p = in, head[13];
    uae_u32 *tmp = malloc (w * 4);
    FILE   *f;

    if (in && out && tmp) {
	for (y = 0; y < oh; y++) {
	    const uae_u32 *s = line (y >> double_y, tmp);

	    *p++ = 0;	/* no filter */
	    for (x = 0; x < w; x++)
		for (i = 0; i <= double_x; i++) {
		    *p++ = s[x] >> 16;
		    *p++ = s[x] >> 8;
		    *p++ = s[x];
		}
	}
	if (compress2 (out, &size, in, raw, 3) == Z_OK && (f = fopen (name, "wb"))) {
	    put32 (head, ow);
	    put32 (head + 4, oh);
	    head[8]  = 8;	/* bits */
	    head[9]  = 2;	/* RGB */
	    head[10] = head[11] = head[12] = 0;
	    ok = fwrite (magic, 1, 8, f) == 8
	      && chunk (f, "IHDR", head, 13)
	      && chunk (f, "IDAT", out, size)
	      && chunk (f, "IEND", out, 0);
	    if (fclose (f))
		ok = 0;
	}
    }
    free (in);
    free (out);
    free (tmp);
    return ok;
}
