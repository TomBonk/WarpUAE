 /*
  * E-UAE - The portable Amiga emulator
  *
  * File access with dos.library, see hostfs.h
  */
#include "sysconfig.h"
#include "sysdeps.h"

#include "machdep/rpt.h"
#include "hostfs.h"

#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dosextens.h>
#include <dos/exall.h>
#include <proto/exec.h>
#include <proto/dos.h>

int hf_error;

static int fail (void)
{
    hf_error = IoErr ();
    if (!hf_error)
	hf_error = ERROR_OBJECT_NOT_FOUND;
    return -1;
}

static uae_u32 ticks_since (uae_u32 then)
{
    return NOW () - then;
}

/* ------------------------------------------------------------------------- */
/* What we know about files. A directory is read at once, and the emulation asks
 * for the same things again and again. Only for some seconds, as other programs
 * may change files. */

#define HASH_SIZE   1024
#define MAX_ENTRIES 6000	/* more than that only while listing one directory */
#define KEEP_SECS   8

struct entry {
    struct entry   *next;
    char           *path;
    struct hf_info  info;
    uae_u32         when;
};

static struct entry *table[HASH_SIZE];
static int entries;

static int lower (int c)
{
    c &= 255;
    if ((c >= 'A' && c <= 'Z') || (c >= 0xc0 && c <= 0xde && c != 0xd7))
	c += 32;
    return c;
}

static int same_path (const char *a, const char *b)
{
    while (lower (*a) == lower (*b)) {
	if (!*a)
	    return 1;
	a++;
	b++;
    }
    return 0;
}

static struct entry **slot (const char *path)
{
    unsigned int h = 0;

    while (*path)
	h = h * 33 + lower (*path++);
    return &table[(h ^ (h >> 10)) % HASH_SIZE];
}

static void free_entry (struct entry **p)
{
    struct entry *e = *p;

    *p = e->next;
    free (e->path);
    free (e);
    entries--;
}

static void forget (const char *path)
{
    struct entry **p = slot (path);

    while (*p) {
	if (same_path ((*p)->path, path))
	    free_entry (p);
	else
	    p = &(*p)->next;
    }
}

static void forget_all (int only_old)
{
    int i;

    for (i = 0; i < HASH_SIZE; i++) {
	struct entry **p = &table[i];
	while (*p) {
	    if (!only_old || ticks_since ((*p)->when) > KEEP_SECS * HF_SECOND)
		free_entry (p);
	    else
		p = &(*p)->next;
	}
    }
}

/* All strings of an entry live in one block behind path */
static struct entry *remember (const char *path, const char *name, const char *comment)
{
    struct entry *e = calloc (1, sizeof *e);
    int l1 = strlen (path) + 1, l2 = strlen (name) + 1;
    struct entry **p;

    if (!e)
	return 0;
    e->path = malloc (l1 + l2 + strlen (comment) + 1);
    if (!e->path) {
	free (e);
	return 0;
    }
    forget (path);
    strcpy (e->path, path);
    e->info.name = e->path + l1;
    strcpy (e->info.name, name);
    e->info.comment = e->info.name + l2;
    strcpy (e->info.comment, comment);
    e->when = NOW ();
    p = slot (path);
    e->next = *p;
    *p = e;
    entries++;
    return e;
}

/* ------------------------------------------------------------------------- */
/* Open files. One buffer for each: it either holds data read ahead, or data
 * which is still to be written. */

#define MAX_FILES   100
#define BUFFER_SIZE 32768

struct file {
    BPTR  fh;
    char *path;
    int   pos;			/* where the emulation is */
    int   fh_pos;		/* where dos.library is, -1: unknown */
    int   size;			/* including what is not written yet */
    int   disk_size;
    uae_u8 *buf;
    int   buf_pos, buf_len;
    int   dirty;
    int   error;		/* of a write after the emulation was told it's OK */
    uae_u32 dirty_since;
};

static struct file files[MAX_FILES];
static int max_file;		/* highest used + 1 */

static int seek_to (struct file *f, int pos)
{
    if (pos > f->disk_size) {
	/* dos.library cannot seek past the end */
	if (SetFileSize (f->fh, pos, OFFSET_BEGINNING) == -1)
	    return fail ();
	f->disk_size = pos;
	f->fh_pos = -1;
    }
    if (f->fh_pos != pos) {
	if (Seek (f->fh, pos, OFFSET_BEGINNING) == -1) {
	    f->fh_pos = -1;
	    return fail ();
	}
	f->fh_pos = pos;
    }
    return 0;
}

static int write_out (struct file *f, const void *data, int pos, int len)
{
    int n;

    if (seek_to (f, pos))
	return -1;
    n = Write (f->fh, (APTR) data, len);
    if (n != len) {
	fail ();
	f->fh_pos = -1;
	return -1;
    }
    f->fh_pos = pos + len;
    if (f->fh_pos > f->disk_size)
	f->disk_size = f->fh_pos;
    return 0;
}

static int flush_file (struct file *f)
{
    if (!f->dirty)
	return 0;
    f->dirty = 0;
    if (write_out (f, f->buf, f->buf_pos, f->buf_len)) {
	f->error = hf_error;
	f->size  = f->disk_size;
	f->buf_len = 0;
	write_log ("hostfs: error %d writing %s\n", hf_error, f->path);
	return -1;
    }
    return 0;
}

/* Somebody else has this file open too: let him see our data, or us his */
static void sync_others (struct file *f, int writing)
{
    int i;

    for (i = 0; i < max_file; i++) {
	struct file *g = &files[i];
	if (g == f || !g->fh || !same_path (g->path, f->path))
	    continue;
	flush_file (g);
	if (g->disk_size > f->disk_size)
	    f->disk_size = g->disk_size;
	if (g->size > f->size)
	    f->size = g->size;
	if (writing)
	    g->buf_len = 0;
    }
}

static struct file *get_file (int fd)
{
    if (fd < 0 || fd >= MAX_FILES || !files[fd].fh) {
	hf_error = ERROR_INVALID_LOCK;
	return 0;
    }
    return &files[fd];
}

static struct file *find_open (const char *path)
{
    int i;

    for (i = 0; i < max_file; i++)
	if (files[i].fh && same_path (files[i].path, path))
	    return &files[i];
    return 0;
}

int hf_open (const char *path, int flags, int mode)
{
    const struct hf_info *info = 0;
    struct file *f;
    int fd, size = 0;

    for (fd = 0; fd < MAX_FILES && files[fd].fh; fd++)
	;
    if (fd == MAX_FILES) {
	hf_error = ERROR_NO_FREE_STORE;
	return -1;
    }
    f = &files[fd];

    if (!(flags & O_TRUNC)) {
	info = hf_examine (path);
	if (info) {
	    if (info->dir) {
		hf_error = ERROR_OBJECT_WRONG_TYPE;
		return -1;
	    }
	    size = info->size;
	} else if (!(flags & O_CREAT) || hf_error != ERROR_OBJECT_NOT_FOUND)
	    return -1;
    }

    f->fh = Open ((STRPTR) path, info ? MODE_OLDFILE : MODE_NEWFILE);
    if (!f->fh)
	return fail ();
    f->path = my_strdup (path);
    f->pos = f->fh_pos = 0;
    f->size = f->disk_size = size;
    f->buf = 0;
    f->buf_len = f->dirty = f->error = 0;
    if (fd >= max_file)
	max_file = fd + 1;
    if (!info)
	forget (path);
    return fd;
}

int hf_close (int fd)
{
    struct file *f = get_file (fd);
    int error;

    if (!f)
	return -1;
    flush_file (f);
    error = f->error;
    if (!Close (f->fh) && !error)
	error = IoErr ();
    f->fh = 0;
    forget (f->path);
    free (f->path);
    free (f->buf);
    if (error) {
	hf_error = error;
	return -1;
    }
    return 0;
}

int hf_read (int fd, void *buffer, int len)
{
    struct file *f = get_file (fd);
    uae_u8 *to = buffer;
    int done = 0;

    if (!f)
	return -1;
    if (flush_file (f))
	return -1;
    sync_others (f, 0);

    while (len > 0) {
	int n = f->buf_pos + f->buf_len - f->pos;

	if (f->pos >= f->buf_pos && n > 0) {
	    if (n > len)
		n = len;
	    memcpy (to, f->buf + (f->pos - f->buf_pos), n);
	} else {
	    int direct = len >= BUFFER_SIZE / 2;

	    if (f->pos >= f->disk_size)
		break;
	    if (!direct && !f->buf && !(f->buf = malloc (BUFFER_SIZE)))
		direct = 1;
	    if (seek_to (f, f->pos))
		return done ? done : -1;
	    n = Read (f->fh, direct ? to : f->buf, direct ? len : BUFFER_SIZE);
	    if (n < 0) {
		f->fh_pos = -1;
		fail ();
		return done ? done : -1;
	    }
	    f->fh_pos += n;
	    if (n == 0)
		break;
	    if (!direct) {
		f->buf_pos = f->pos;
		f->buf_len = n;
		continue;
	    }
	}
	f->pos += n;
	to     += n;
	len    -= n;
	done   += n;
    }
    return done;
}

int hf_write (int fd, const void *buffer, int len)
{
    struct file *f = get_file (fd);

    if (!f)
	return -1;
    if (f->error) {
	hf_error = f->error;
	f->error = 0;
	return -1;
    }
    if (len <= 0)
	return 0;
    sync_others (f, 1);

    if (f->dirty && (f->pos != f->buf_pos + f->buf_len || f->buf_len + len > BUFFER_SIZE))
	if (flush_file (f)) {
	    f->error = 0;
	    return -1;
	}

    if (len >= BUFFER_SIZE || (!f->buf && !(f->buf = malloc (BUFFER_SIZE)))) {
	f->buf_len = 0;
	if (write_out (f, buffer, f->pos, len))
	    return -1;
    } else {
	if (!f->dirty) {
	    f->dirty       = 1;
	    f->dirty_since = NOW ();
	    f->buf_pos     = f->pos;
	    f->buf_len     = 0;
	}
	memcpy (f->buf + f->buf_len, buffer, len);
	f->buf_len += len;
    }
    f->pos += len;
    if (f->pos > f->size)
	f->size = f->pos;
    return len;
}

int hf_lseek (int fd, int offset, int whence)
{
    struct file *f = get_file (fd);

    if (!f)
	return -1;
    if (whence == SEEK_CUR)
	offset += f->pos;
    else if (whence == SEEK_END) {
	sync_others (f, 0);
	offset += f->size;
    }
    if (offset < 0) {
	hf_error = ERROR_SEEK_ERROR;
	return -1;
    }
    f->pos = offset;
    return offset;
}

int hf_set_size (int fd, int size)
{
    struct file *f = get_file (fd);

    if (!f || flush_file (f))
	return -1;
    sync_others (f, 1);
    f->fh_pos  = -1;
    f->buf_len = 0;
    if (SetFileSize (f->fh, size, OFFSET_BEGINNING) == -1)
	return fail ();
    f->size = f->disk_size = size;
    if (f->pos > size)
	f->pos = size;
    forget (f->path);
    return size;
}

void hf_flush (void)
{
    int i;

    for (i = 0; i < max_file; i++)
	if (files[i].fh)
	    flush_file (&files[i]);
}

void hf_close_all (void)
{
    int i;

    for (i = 0; i < max_file; i++)
	if (files[i].fh)
	    hf_close (i);
}

void hf_poll (void)
{
    static uae_u32 last_purge;
    int i;

    /* Before the clock wraps around and old entries look like new ones */
    if (ticks_since (last_purge) > KEEP_SECS * HF_SECOND) {
	last_purge = NOW ();
	if (entries)
	    forget_all (1);
    }

    for (i = 0; i < max_file; i++)
	if (files[i].fh && files[i].dirty
	    && ticks_since (files[i].dirty_since) > 2 * HF_SECOND)
	    flush_file (&files[i]);
}

/* ------------------------------------------------------------------------- */

static const char *file_part (const char *path)
{
    const char *p = path + strlen (path);

    while (p > path && p[-1] != '/' && p[-1] != ':')
	p--;
    return p;
}

const struct hf_info *hf_examine (const char *path)
{
    static struct hf_info open_info;
    struct file *f = find_open (path);
    struct entry *e;

    for (e = *slot (path); e; e = e->next)
	if (same_path (e->path, path)) {
	    if (!f && ticks_since (e->when) > KEEP_SECS * HF_SECOND)
		e = 0;
	    break;
	}

    if (!e) {
	struct FileInfoBlock *fib = AllocDosObject (DOS_FIB, 0);
	BPTR lock;
	int ok = 0;

	if (!fib) {
	    hf_error = ERROR_NO_FREE_STORE;
	    return 0;
	}
	lock = Lock ((STRPTR) path, SHARED_LOCK);
	if (lock) {
	    ok = Examine (lock, fib);
	    if (!ok)
		fail ();
	    UnLock (lock);
	} else {
	    fail ();
	    if (f && hf_error == ERROR_OBJECT_IN_USE)
		ok = ExamineFH (f->fh, fib);	/* we are writing it */
	}
	if (ok) {
	    if (entries > MAX_ENTRIES)
		forget_all (0);
	    /* The name of a root directory is that of the volume */
	    e = remember (path, fib->fib_FileName, fib->fib_Comment);
	    if (e) {
		e->info.dir        = fib->fib_DirEntryType > 0;
		e->info.protection = fib->fib_Protection & 255;
		e->info.size       = fib->fib_Size;
		e->info.blocks     = fib->fib_NumBlocks;
		e->info.days       = fib->fib_Date.ds_Days;
		e->info.mins       = fib->fib_Date.ds_Minute;
		e->info.ticks      = fib->fib_Date.ds_Tick;
	    } else
		hf_error = ERROR_NO_FREE_STORE;
	} else if (f) {
	    /* A file which is just being created and may not be looked at */
	    FreeDosObject (DOS_FIB, fib);
	    memset (&open_info, 0, sizeof open_info);
	    open_info.name    = (char *) file_part (f->path);
	    open_info.comment = "";
	    open_info.size    = f->size;
	    open_info.blocks  = (f->size + 511) / 512;
	    return &open_info;
	}
	FreeDosObject (DOS_FIB, fib);
    }
    if (!e)
	return 0;
    if (f && (uae_u32) f->size != e->info.size) {
	e->info.size   = f->size;
	e->info.blocks = (f->size + 511) / 512;
    }
    return &e->info;
}

#define EXALL_SIZE 16384

int hf_list (const char *path, void (*func) (void *arg, const char *name), void *arg)
{
    struct ExAllControl *eac;
    struct ExAllData *buffer;
    char **names = 0;
    int count = 0, room = 0, i, more, base, error = 0;
    char full[1024];
    BPTR lock;

    base = strlen (path);
    if (base > (int) sizeof full - 120) {
	hf_error = ERROR_OBJECT_NOT_FOUND;
	return -1;
    }
    strcpy (full, path);
    if (base && full[base - 1] != '/' && full[base - 1] != ':')
	full[base++] = '/';

    lock = Lock ((STRPTR) path, SHARED_LOCK);
    if (!lock)
	return fail ();
    eac    = AllocDosObject (DOS_EXALLCONTROL, 0);
    buffer = malloc (EXALL_SIZE);
    if (!eac || !buffer) {
	error = ERROR_NO_FREE_STORE;
	goto out;
    }
    forget_all (entries <= MAX_ENTRIES);

    eac->eac_LastKey     = 0;
    eac->eac_MatchString = 0;
    eac->eac_MatchFunc   = 0;
    do {
	struct ExAllData *ed;

	more = ExAll (lock, buffer, EXALL_SIZE, ED_COMMENT, eac);
	if (!more) {
	    error = IoErr ();
	    if (error == ERROR_NO_MORE_ENTRIES)
		error = 0;
	}
	if (eac->eac_Entries == 0)
	    continue;
	for (ed = buffer; ed; ed = ed->ed_Next) {
	    const char *name = (const char *) ed->ed_Name;
	    struct entry *e;

	    if (strlen (name) > 110)
		continue;
	    strcpy (full + base, name);
	    if (!find_open (full) && (e = remember (full, name, ed->ed_Comment ? (char *) ed->ed_Comment : ""))) {
		e->info.dir        = ed->ed_Type > 0;
		e->info.protection = ed->ed_Prot & 255;
		e->info.size       = ed->ed_Size;
		e->info.blocks     = (ed->ed_Size + 511) / 512;
		e->info.days       = ed->ed_Days;
		e->info.mins       = ed->ed_Mins;
		e->info.ticks      = ed->ed_Ticks;
	    }
	    if (count == room) {
		char **n = realloc (names, (room += 256) * sizeof *n);
		if (!n) {
		    room  = count;
		    error = ERROR_NO_FREE_STORE;
		    break;
		}
		names = n;
	    }
	    names[count++] = my_strdup (name);
	}
    } while (more);

out:
    free (buffer);
    if (eac)
	FreeDosObject (DOS_EXALLCONTROL, eac);
    UnLock (lock);

    for (i = 0; i < count; i++) {
	func (arg, names[i]);
	free (names[i]);
    }
    free (names);
    if (error) {
	hf_error = error;
	return -1;
    }
    return count;
}

/* ------------------------------------------------------------------------- */

int hf_mkdir (const char *path)
{
    BPTR lock = CreateDir ((STRPTR) path);

    if (!lock)
	return fail ();
    UnLock (lock);
    forget (path);
    return 0;
}

int hf_delete (const char *path)
{
    if (!DeleteFile ((STRPTR) path))
	return fail ();
    forget (path);
    return 0;
}

int hf_rename (const char *from, const char *to)
{
    if (!Rename ((STRPTR) from, (STRPTR) to))
	return fail ();
    forget_all (0);		/* it can be a directory */
    return 0;
}

int hf_set_protection (const char *path, uae_u32 protection)
{
    if (!SetProtection ((STRPTR) path, protection))
	return fail ();
    forget (path);
    return 0;
}

int hf_set_comment (const char *path, const char *comment)
{
    if (!SetComment ((STRPTR) path, (STRPTR) comment))
	return fail ();
    forget (path);
    return 0;
}

int hf_set_date (const char *path, long days, long mins, long ticks)
{
    struct DateStamp ds;
    struct file *f = find_open (path);

    if (f)
	flush_file (f);
    ds.ds_Days   = days;
    ds.ds_Minute = mins;
    ds.ds_Tick   = ticks;
    if (!SetFileDate ((STRPTR) path, &ds))
	return fail ();
    forget (path);
    return 0;
}

int hf_is_readonly (const char *path)
{
    struct InfoData *info = AllocVec (sizeof *info, MEMF_ANY | MEMF_CLEAR);
    int readonly = 0;
    BPTR lock;

    if (info) {
	lock = Lock ((STRPTR) path, SHARED_LOCK);
	if (lock) {
	    if (Info (lock, info))
		readonly = info->id_DiskState == ID_WRITE_PROTECTED;
	    UnLock (lock);
	}
	FreeVec (info);
    }
    return readonly;
}
