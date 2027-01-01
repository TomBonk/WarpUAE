 /*
  * E-UAE - The portable Amiga emulator
  *
  * Hardfiles with dos.library. All access goes through a cache, because the
  * file system of the emulated Amiga reads and writes in small pieces, and each
  * OS call costs a lot of time (and more so over a network).
  *
  * dos.library knows files up to 2 GB. A larger disk is made of several files:
  * disk.hdf, disk.hdf.001, disk.hdf.002 ... All but the last must have a size
  * which is a multiple of 32 KB. Put together (copy /b, cat) they are an
  * ordinary hardfile.
  *
  * Changes are written when the emulated Amiga has not written for a second, at
  * the latest after five.
  */
#include "sysconfig.h"
#include "sysdeps.h"

#include "filesys.h"
#include "machdep/rpt.h"
#include "hostfs.h"

#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>

#define LINE_SIZE 32768
#define LINES     128		/* 4 MB */
#define MAX_HDF   (2 * MAX_FILESYSTEM_UNITS + 2)
#define MAX_PARTS 256

struct part {
    BPTR     fh;
    int      pos;		/* of fh, -1: unknown */
    uae_u32  first, lines;	/* lines of the image it holds */
};

struct image {
    int      users;		/* 0: not open */
    int      readonly;
    uae_u64  size;
    char    *path;
    int      parts;
    struct part *part;
};

struct line {
    struct image *image;	/* 0: unused */
    uae_u32 number;
    uae_u32 used;		/* time of the last use */
    int     len;		/* less than LINE_SIZE at the end of the file */
    int     from, to;		/* changed part, empty if from == to */
    uae_u8 *data;
};

static struct image images[MAX_HDF];
static struct line  lines[LINES];
static uae_u32      clock_;
static int          dirty_lines;
static uae_u32      dirty_since, last_write;

/* The file with this line, at the given place in the line */
static struct part *position (struct image *im, uae_u32 number, int offset)
{
    struct part *p = im->part;
    int i, pos;

    for (i = 1; i < im->parts && number >= p->first + p->lines; i++)
	p++;
    pos = (number - p->first) * LINE_SIZE + offset;
    if (p->pos != pos) {
	p->pos = -1;
	if (Seek (p->fh, pos, OFFSET_BEGINNING) == -1)
	    return 0;
	p->pos = pos;
    }
    return p;
}

static void close_parts (struct image *im)
{
    int i;

    for (i = 0; i < im->parts; i++)
	Close (im->part[i].fh);
    free (im->part);
    free (im->path);
    im->part  = 0;
    im->path  = 0;
    im->parts = im->users = 0;
}

static int write_line (struct line *l)
{
    int len = l->to - l->from, ok;
    struct part *p;

    if (!len)
	return 1;
    p  = position (l->image, l->number, l->from);
    ok = p && Write (p->fh, l->data + l->from, len) == len;
    if (ok)
	p->pos += len;
    else {
	if (p)
	    p->pos = -1;
	write_log ("hdf: error %d writing %s\n", (int) IoErr (), l->image->path);
    }
    l->from = l->to = 0;
    dirty_lines--;
    return ok;
}

/* In the order they have in the file */
static void flush_image (struct image *im)
{
    while (dirty_lines) {
	struct line *first = 0;
	int i;

	for (i = 0; i < LINES; i++) {
	    struct line *l = &lines[i];
	    if (l->image && (!im || l->image == im) && l->from != l->to
		&& (!first || l->image < first->image
		    || (l->image == first->image && l->number < first->number)))
		first = l;
	}
	if (!first)
	    break;
	write_line (first);
    }
}

void hdf_flush (void)
{
    flush_image (0);
}

void hdf_close_all (void)
{
    int i;

    flush_image (0);
    for (i = 0; i < MAX_HDF; i++)
	if (images[i].parts)
	    close_parts (&images[i]);
}

void hdf_poll (void)
{
    if (dirty_lines) {
	uae_u32 now = NOW (), second = HF_SECOND;

	if (now - last_write > second || now - dirty_since > 5 * second)
	    flush_image (0);
    }
}

static struct line *get_line (struct image *im, uae_u32 number)
{
    struct line *l, *oldest = 0;
    struct part *p;
    uae_u64 rest;
    int i;

    clock_++;
    for (i = 0; i < LINES; i++) {
	l = &lines[i];
	if (l->image == im && l->number == number) {
	    l->used = clock_;
	    return l;
	}
	if (!oldest || !l->image || (oldest->image && clock_ - l->used > clock_ - oldest->used))
	    oldest = l;
    }

    l = oldest;
    if (l->image && l->from != l->to)
	flush_image (l->image);
    l->image = 0;
    if (!l->data && !(l->data = malloc (LINE_SIZE)))
	return 0;
    rest = im->size - (uae_u64) number * LINE_SIZE;
    l->len = rest > LINE_SIZE ? LINE_SIZE : (int) rest;
    if (!(p = position (im, number, 0)) || Read (p->fh, l->data, l->len) != l->len) {
	if (p)
	    p->pos = -1;
	write_log ("hdf: error %d reading %s\n", (int) IoErr (), im->path);
	return 0;
    }
    p->pos   += l->len;
    l->image  = im;
    l->number = number;
    l->used   = clock_;
    l->from   = l->to = 0;
    return l;
}

static struct image *get_image (struct hardfiledata *hfd, uae_u64 offset, int len)
{
    struct image *im;

    if (hfd->handle < 1 || hfd->handle > MAX_HDF)
	return 0;
    im = &images[hfd->handle - 1];
    if (!im->parts || len < 0 || offset + hfd->offset + len > im->size) {
	write_log ("hdf: access past the end of %s\n", im->path ? im->path : "?");
	return 0;
    }
    return im;
}

int hdf_read (struct hardfiledata *hfd, void *buffer, uae_u64 offset, int len)
{
    struct image *im = get_image (hfd, offset, len);
    uae_u64 pos = offset + hfd->offset;
    int done = 0;

    if (!im)
	return 0;
    while (done < len) {
	struct line *l = get_line (im, (uae_u32) (pos / LINE_SIZE));
	int at = (int) (pos & (LINE_SIZE - 1)), n;

	if (!l)
	    break;
	n = l->len - at;
	if (n > len - done)
	    n = len - done;
	memcpy ((uae_u8 *) buffer + done, l->data + at, n);
	done += n;
	pos  += n;
    }
    return done;
}

int hdf_write (struct hardfiledata *hfd, void *buffer, uae_u64 offset, int len)
{
    struct image *im = get_image (hfd, offset, len);
    uae_u64 pos = offset + hfd->offset;
    int done = 0;

    if (!im || im->readonly)
	return 0;
    while (done < len) {
	struct line *l = get_line (im, (uae_u32) (pos / LINE_SIZE));
	int at = (int) (pos & (LINE_SIZE - 1)), n;

	if (!l)
	    break;
	n = l->len - at;
	if (n > len - done)
	    n = len - done;
	memcpy (l->data + at, (uae_u8 *) buffer + done, n);
	if (l->from == l->to) {
	    if (!dirty_lines++)
		dirty_since = NOW ();
	    l->from = at;
	    l->to   = at + n;
	} else {
	    if (at < l->from)
		l->from = at;
	    if (at + n > l->to)
		l->to = at + n;
	}
	done += n;
	pos  += n;
    }
    last_write = NOW ();
    return done;
}

static int open_parts (struct image *im, const char *name, const struct hf_info *info, int readonly)
{
    char *path = malloc (strlen (name) + 5);

    im->parts    = 0;
    im->size     = 0;
    im->users    = 0;
    im->readonly = 0;
    im->path     = my_strdup (name);
    im->part     = calloc (MAX_PARTS, sizeof (struct part));
    if (!path || !im->path || !im->part)
	goto failed;
    strcpy (path, name);

    while (info && !info->dir && im->parts < MAX_PARTS) {
	struct part *p = &im->part[im->parts];

	if (info->size > 0x7fffffff) {
	    write_log ("hdf: %s is too big. The limit is 2 GB for one file, but a disk can have\n"
		       "several of them (x.hdf, x.hdf.001, ...)\n", path);
	    goto failed;
	}
	if (im->size % LINE_SIZE) {
	    write_log ("hdf: the size of the file before %s is not a multiple of 32 KB\n", path);
	    goto failed;
	}
	if ((info->protection & FIBF_WRITE) != 0 || hf_is_readonly (path)) {
	    im->readonly = 1;
	    if (!readonly) {
		write_log ("hdf: %s is write protected\n", path);
		goto failed;
	    }
	}
	p->first = (uae_u32) (im->size / LINE_SIZE);
	p->lines = (info->size + LINE_SIZE - 1) / LINE_SIZE;
	p->pos   = 0;
	im->size += info->size;
	if (!(p->fh = Open ((STRPTR) path, MODE_OLDFILE))) {
	    write_log ("hdf: error %d opening %s\n", (int) IoErr (), path);
	    goto failed;
	}
	im->parts++;
	sprintf (path, "%s.%03d", name, im->parts);
	info = hf_examine (path);
    }
    free (path);
    if (im->parts > 1)
	write_log ("hdf: %s has %d parts, %u MB\n", name, im->parts, (unsigned int) (im->size >> 20));
    return 1;

  failed:
    free (path);
    close_parts (im);
    return 0;
}

int hdf_open (struct hardfiledata *hfd, const char *name)
{
    const struct hf_info *info = hf_examine (name);
    struct image *im = 0;
    const char *file;
    int i;

    hfd->handle = 0;
    if (!info || info->dir) {
	write_log ("hdf: %s not found\n", name);
	return 0;
    }
    for (i = 0; i < MAX_HDF; i++)
	if (images[i].parts && strcasecmp (images[i].path, name) == 0
	    && (hfd->readonly || !images[i].readonly)) {
	    im = &images[i];
	    break;
	}
    if (!im) {
	for (i = 0; i < MAX_HDF && images[i].parts; i++)
	    ;
	if (i == MAX_HDF || !open_parts (&images[i], name, info, hfd->readonly))
	    return 0;
	im = &images[i];
    }
    im->users++;

    file = name + strlen (name);
    while (file > name && file[-1] != '/' && file[-1] != ':')
	file--;
    strcpy (hfd->vendor_id, "UAE");
    strncpy (hfd->product_id, file, 15);
    strcpy (hfd->product_rev, "0.2");

    hfd->handle      = i + 1;
    hfd->cache       = 0;
    hfd->cache_valid = 0;
    hfd->size = hfd->size2 = im->size & ~(uae_u64) 511;
    hfd->blocksize   = 512;
    return 1;
}

int hdf_dup (struct hardfiledata *dhfd, const struct hardfiledata *shfd)
{
    if (shfd->handle > 0) {
	dhfd->handle = shfd->handle;
	images[shfd->handle - 1].users++;
    }
    return 0;
}

void hdf_close (struct hardfiledata *hfd)
{
    struct image *im;
    int i;

    if (hfd->handle < 1 || hfd->handle > MAX_HDF)
	return;
    im = &images[hfd->handle - 1];
    hfd->handle = 0;
    if (!im->parts || --im->users > 0)
	return;
    flush_image (im);
    for (i = 0; i < LINES; i++)
	if (lines[i].image == im)
	    lines[i].image = 0;
    close_parts (im);
}
