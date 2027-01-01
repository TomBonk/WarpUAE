/*
 * E-UAE - The portable Amiga emulator
 *
 * CD drive which plays image files: ISO, BIN + CUE (one or more files, also with
 * audio tracks). There is one drive, unit 0.
 */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "memory.h"
#include "custom.h"
#include "blkdev.h"
#include "cdimage.h"
#include "cdrom.h"

#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>

#define MAX_TRACKS 99
#define AHEAD      32		/* sectors read at once */

struct track {
    int  audio;
    int  start;			/* first sector, on the disc */
    int  end;
    int  file;
    int  offset;		/* of this sector in the file */
    int  size;			/* of a sector: 2048, 2336 or 2352 */
    int  skip;			/* to the user data */
    int  swapped;		/* big endian samples */
};

static struct track tracks[MAX_TRACKS + 1];
static int          track_count, leadout;
static BPTR         files[MAX_TRACKS];
static int          file_count;
static char         image_name[256];
static int          change_id = 1;

/* Two of them, so music and data do not throw each other out */
static struct ahead {
    uae_u8 *data;
    int     track, first, count;
} ahead[2];

static int playing, paused, status_play;	/* status_play: what qcode tells */
static int play_pos, play_end;
static int play_frac;				/* position in the sector, 16.16 samples */
static int play_next;				/* the next sample of the sector to fetch */
static int play_volume = 100;
static int mixed;				/* the sound output asks for music */

/***************************************************************************/

static void close_image (void)
{
    int i;

    for (i = 0; i < file_count; i++)
	Close (files[i]);
    file_count  = 0;
    track_count = 0;
    leadout     = 0;
    playing     = paused = 0;
    ahead[0].count = ahead[1].count = 0;
}

static int file_size (BPTR f)
{
    int size;

    Seek (f, 0, OFFSET_END);
    size = Seek (f, 0, OFFSET_BEGINNING);
    return size;
}

/* name is relative to the CUE file */
static BPTR open_part (const char *cue, const char *name)
{
    char path[512];
    int n;

    for (n = strlen (cue); n > 0 && cue[n - 1] != '/' && cue[n - 1] != ':'; n--)
	;
    if (strchr (name, ':'))
	n = 0;
    if (n + strlen (name) >= sizeof path)
	return 0;
    memcpy (path, cue, n);
    strcpy (path + n, name);
    return Open ((STRPTR) path, MODE_OLDFILE);
}

static int frames (const char *s)
{
    int m = 0, sec = 0, f = 0;

    sscanf (s, "%d:%d:%d", &m, &sec, &f);
    return (m * 60 + sec) * 75 + f;
}

static char *word (char **s)
{
    char *p = *s, *w;

    while (*p == ' ' || *p == '\t')
	p++;
    if (*p == '"') {
	w = ++p;
	while (*p && *p != '"')
	    p++;
    } else {
	w = p;
	while (*p && *p != ' ' && *p != '\t')
	    p++;
    }
    if (*p)
	*p++ = 0;
    *s = p;
    return w;
}

/* A file is complete: where does it end on the disc? */
static int finish_file (int base, int first_track)
{
    struct track *t;
    int size, end;

    if (!file_count || first_track == track_count)
	return base;
    t    = &tracks[track_count - 1];
    size = file_size (files[file_count - 1]);
    end  = t->start + (size - t->offset) / t->size;
    t->end = end;
    return end;
}

static int parse_cue (const char *name, char *text)
{
    int base = 0;		/* sector where the current file begins */
    int first = 0;		/* first track of this file */
    int last_index = 0, last_offset = 0;
    int pregap = 0;		/* silence which is not in the files */
    int swapped = 0, header = 0;
    char *line, *next;
    struct track *t = 0;

    for (line = text; line && *line; line = next) {
	char *key;

	if ((next = strpbrk (line, "\r\n")))
	    for (*next++ = 0; *next == '\r' || *next == '\n'; next++)
		;
	key = word (&line);
	if (!strcasecmp (key, "FILE")) {
	    char *file = word (&line), *type = word (&line);

	    base   = finish_file (base, first);
	    first  = track_count;
	    pregap = 0;
	    last_index = last_offset = 0;
	    t = 0;
	    header  = !strcasecmp (type, "WAVE") ? 44 : 0;
	    swapped = !strcasecmp (type, "MOTOROLA");
	    if (!header && !swapped && strcasecmp (type, "BINARY")) {
		write_log ("CD: %s files are not supported\n", type);
		return 0;
	    }
	    if (file_count == MAX_TRACKS || !(files[file_count] = open_part (name, file))) {
		write_log ("CD: cannot open %s\n", file);
		return 0;
	    }
	    file_count++;
	    last_offset = header;
	} else if (!strcasecmp (key, "TRACK")) {
	    char *mode;

	    word (&line);
	    mode = word (&line);
	    if (!file_count || track_count == MAX_TRACKS)
		return 0;
	    t = &tracks[track_count++];
	    memset (t, 0, sizeof *t);
	    t->file    = file_count - 1;
	    t->swapped = swapped;
	    t->start   = -1;
	    t->size    = 2352;
	    if (!strcasecmp (mode, "AUDIO"))
		t->audio = 1;
	    else if (!strcasecmp (mode, "MODE1/2352"))
		t->skip = 16;
	    else if (!strcasecmp (mode, "MODE2/2352"))
		t->skip = 24;
	    else if (!strcasecmp (mode, "MODE2/2336")) {
		t->size = 2336;
		t->skip = 8;
	    } else if (!strcasecmp (mode, "MODE1/2048") || !strcasecmp (mode, "MODE2/2048"))
		t->size = 2048;
	    else {
		write_log ("CD: unknown track mode %s\n", mode);
		return 0;
	    }
	} else if (!strcasecmp (key, "PREGAP") && t)
	    pregap += frames (word (&line));
	else if (!strcasecmp (key, "INDEX") && t) {
	    int number = atoi (word (&line));
	    int at     = frames (word (&line));
	    struct track *before = track_count - 1 > first ? t - 1 : t;

	    /* What lies in between has the sector size of the track before,
	     * except for the part after our index 0 */
	    last_offset += (at - last_index) * (number == 0 || t->end == 0 ? before->size : t->size);
	    last_index   = at;
	    if (number == 0)
		t->end = 1;	/* only to remember it */
	    if (number <= 1 && t > tracks && before != t && before->end <= 1)
		before->end = base + at + pregap;
	    if (number == 1) {
		t->start  = base + at + pregap;
		t->offset = last_offset;
		t->end    = 0;
	    }
	}
    }
    leadout = finish_file (base, first);
    for (t = tracks; t < tracks + track_count; t++)
	if (t->start < 0)
	    return 0;
    return track_count > 0;
}

static int open_image (const char *name)
{
    BPTR f;
    int size, n = strlen (name), ok = 0;

    close_image ();
    strcpy (image_name, name);
    change_id++;
    if (!*name)
	return 0;
    if (!(f = Open ((STRPTR) name, MODE_OLDFILE))) {
	write_log ("CD: cannot open %s\n", name);
	return 0;
    }
    size = file_size (f);
    if (n > 4 && !strcasecmp (name + n - 4, ".cue")) {
	char *text = size < 100000 ? calloc (1, size + 1) : 0;

	if (text && Read (f, text, size) == size)
	    ok = parse_cue (name, text);
	free (text);
	Close (f);
    } else {
	static const uae_u8 sync[12] = { 0, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 0 };
	uae_u8 head[16];
	struct track *t = tracks;

	memset (head, 0, sizeof head);
	Read (f, head, sizeof head);
	memset (t, 0, sizeof *t);
	t->size = 2048;
	if (!memcmp (head, sync, 12)) {
	    t->size = 2352;
	    t->skip = head[15] == 2 ? 24 : 16;
	}
	files[0]    = f;
	file_count  = 1;
	track_count = 1;
	leadout = t->end = size / t->size;
	ok = leadout > 16;
    }
    if (!ok) {
	write_log ("CD: %s is not a usable image\n", name);
	close_image ();
	return 0;
    }
    write_log ("CD: %s, %d tracks, %d MB\n", name, track_count, leadout / 512);
    return 1;
}

/* The configuration may have changed */
static void check_image (void)
{
    currprefs.cd_speed = changed_prefs.cd_speed;
    if (change_id > 1 && !strcmp (currprefs.cdimage, changed_prefs.cdimage)
	&& !strcmp (image_name, currprefs.cdimage))
	return;
    if (strcmp (currprefs.cdimage, changed_prefs.cdimage))
	strcpy (currprefs.cdimage, changed_prefs.cdimage);
    if (strcmp (image_name, currprefs.cdimage)) {
	open_image (currprefs.cdimage);
#ifdef SCSIEMU
	{
	    extern void scsi_do_disk_change (int device_id, int insert);
	    scsi_do_disk_change (1, track_count > 0);
	}
#endif
    }
}

static const struct track *find_track (int sector)
{
    int i;

    for (i = track_count - 1; i > 0 && sector < tracks[i].start; i--)
	;
    return &tracks[i];
}

/* A whole sector as it is in the file, or 0 in gaps and at errors */
static const uae_u8 *get_sector (int sector, struct ahead *a, const struct track **track)
{
    const struct track *t = find_track (sector);
    int n;

    *track = t;
    if (sector < t->start || sector >= t->end)
	return 0;
    if (a->count && a->track == t - tracks && sector >= a->first && sector < a->first + a->count)
	return a->data + (sector - a->first) * t->size;

    if (!a->data && !(a->data = malloc (AHEAD * 2352)))
	return 0;
    n = t->end - sector;
    if (n > AHEAD)
	n = AHEAD;
    a->count = 0;
    if (Seek (files[t->file], t->offset + (sector - t->start) * t->size, OFFSET_BEGINNING) == -1)
	return 0;
    n = Read (files[t->file], a->data, n * t->size) / t->size;
    if (n < 1) {
	write_log ("CD: error %d reading sector %d\n", (int) IoErr (), sector);
	return 0;
    }
    a->track = t - tracks;
    a->first = sector;
    a->count = n;
    return a->data;
}

/***************************************************************************
 * Sound
 */

void cdimage_mix (uae_s16 *buffer, int samples, int stereo, int rate)
{
    static uae_s16 silence[2 * 588];
    static int l0, r0, l1, r1;		/* between these two samples */
    const uae_u8 *s = 0;
    const struct track *t = 0;
    int have = -1, step = rate > 0 ? (int) (44100.0 * 65536.0 / rate) : 0;
    int volume = play_volume * 256 / 100;

    if (!playing || paused || rate <= 0)
	return;
    mixed = 50;
    for (; samples > 0; samples--) {
	int l, r, v, f;
	const uae_u8 *p;

	/* the high part of play_frac is the next sample to fetch */
	while (play_next <= play_frac >> 16) {
	    if (play_next == 588) {
		play_next  = 0;
		play_frac -= 588 << 16;
		play_pos++;
		continue;
	    }
	    if (have != play_pos) {
		if (play_pos >= play_end) {
		    playing     = 0;
		    status_play = CDIMAGE_FINISHED;
		    l1 = r1 = 0;
		    return;
		}
		s = get_sector (play_pos, &ahead[1], &t);
		if (!s || !t->audio)
		    s = (const uae_u8 *) silence;
		have = play_pos;
	    }
	    p  = s + play_next++ * 4;
	    l0 = l1;
	    r0 = r1;
	    if (t->swapped) {
		l1 = (uae_s16) ((p[0] << 8) | p[1]);
		r1 = (uae_s16) ((p[2] << 8) | p[3]);
	    } else {
		l1 = (uae_s16) ((p[1] << 8) | p[0]);
		r1 = (uae_s16) ((p[3] << 8) | p[2]);
	    }
	}
	f = (play_frac & 0xffff) >> 2;
	l = (l0 + ((l1 - l0) * f >> 14)) * volume >> 8;
	r = (r0 + ((r1 - r0) * f >> 14)) * volume >> 8;
	if (stereo) {
	    v = buffer[0] + l;
	    *buffer++ = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
	    v = buffer[0] + r;
	    *buffer++ = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
	} else {
	    v = buffer[0] + (l + r) / 2;
	    *buffer++ = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
	}
	play_frac += step;
    }
}

/***************************************************************************
 * Interface of blkdev.c
 */

static int play_lsn (int start, int end);

static int msf2lsn (uae_u32 msf)
{
    return ((msf >> 16) & 255) * 60 * 75 + ((msf >> 8) & 255) * 75 + (msf & 255) - 150;
}

static void put_msf (uae_u8 *p, int frames)
{
    p[0] = frames / (60 * 75);
    p[1] = frames / 75 % 60;
    p[2] = frames % 75;
}

static int open_bus (int flags)
{
    check_image ();
    return 1;
}

static void close_bus (void)
{
    close_image ();
    image_name[0] = 0;
}

static int open_device (int unit)
{
    return unit == 0;
}

static void close_device (int unit)
{
}

static struct device_info *device_info (int unit, struct device_info *di)
{
    if (unit != 0)
	return 0;
    check_image ();
    memset (di, 0, sizeof *di);
    di->type            = INQ_ROMD;
    di->media_inserted  = track_count > 0;
    di->write_protected = 1;
    di->bytespersector  = 2048;
    di->cylinders       = leadout;
    di->trackspercylinder = di->sectorspertrack = 1;
    di->id              = 1;
    strcpy (di->label, "CD image");
    return di;
}

static int pause_audio (int unit, int on)
{
    paused = on != 0;
    if (playing)
	status_play = paused ? 0x12 : 0x11;
    return 1;
}

static int stop_audio (int unit)
{
    playing = paused = 0;
    status_play = 0x15;
    return 1;
}

static int play_lsn (int start, int end)
{
    if (start < 0)
	start = 0;
    if (end > leadout)
	end = leadout;
    if (start >= end || find_track (start)->audio == 0) {
	status_play = 0x15;
	return 0;
    }
    play_pos    = start;
    play_end    = end;
    play_frac   = 0;
    play_next   = 0;
    playing     = 1;
    paused      = 0;
    status_play = 0x11;
    return 1;
}

static int play_audio (int unit, uae_u32 start, uae_u32 end, int scan)
{
    return play_lsn (msf2lsn (start), msf2lsn (end));
}

/* As the answer to READ SUB-CHANNEL */
static const uae_u8 *read_qcode (int unit)
{
    static uae_u8 buf[16];
    const struct track *t;

    if (!track_count)
	return 0;
    t = find_track (play_pos);
    memset (buf, 0, sizeof buf);
    buf[1] = status_play ? status_play : 0x15;
    buf[3] = 12;
    buf[4] = 1;
    buf[5] = 0x10 | (t->audio ? 0 : 4);
    buf[6] = t - tracks + 1;
    buf[7] = play_pos >= t->start;
    put_msf (buf + 9, play_pos + 150);
    put_msf (buf + 13, play_pos >= t->start ? play_pos - t->start : t->start - play_pos);
    return buf;
}

/* As the answer to READ TOC, format 2 */
static const uae_u8 *read_toc (int unit)
{
    static uae_u8 buf[4 + (MAX_TRACKS + 3) * 11];
    uae_u8 *p = buf + 4;
    int i, len;

    if (!track_count)
	return 0;
    memset (buf, 0, sizeof buf);
    for (i = 0; i < track_count + 3; i++, p += 11) {
	/* the order of the lead-in: A0, A1, A2, tracks */
	const struct track *t = i == 0 ? &tracks[0] : i < 3 ? &tracks[track_count - 1] : &tracks[i - 3];

	p[0] = 1;
	p[1] = 0x10 | (t->audio ? 0 : 4);
	p[3] = i < 3 ? 0xa0 + i : i - 2;
	if (i == 0)
	    p[8] = 1;
	else if (i == 1)
	    p[8] = track_count;
	else
	    put_msf (p + 8, (i == 2 ? leadout : t->start) + 150);
    }
    len = p - buf - 2;
    buf[0] = len >> 8;
    buf[1] = len;
    buf[2] = buf[3] = 1;
    return buf;
}

static const uae_u8 *read_sector (int unit, int sector)
{
    const struct track *t;
    const uae_u8 *s;

    if (!track_count || !(s = get_sector (sector, &ahead[0], &t)) || t->audio)
	return 0;
    return s + t->skip;
}

/***************************************************************************
 * Interface of akiko.c
 */

int cdimage_media (void)
{
    check_image ();
    return track_count > 0;
}

int cdimage_id (void)
{
    return change_id;
}

void cdimage_get_toc (struct cdimage_toc *toc)
{
    int i;

    check_image ();
    memset (toc, 0, sizeof *toc);
    toc->tracks = track_count;
    for (i = 0; i < track_count; i++) {
	toc->start[i] = tracks[i].start;
	toc->data[i]  = !tracks[i].audio;
    }
    toc->start[i] = leadout;
}

int cdimage_is_data (int sector)
{
    return track_count && sector >= 0 && sector < leadout && !find_track (sector)->audio;
}

int cdimage_read_raw (int sector, uae_u8 *buf)
{
    const struct track *t;
    const uae_u8 *s;

    if (!track_count || sector < 0 || !(s = get_sector (sector, &ahead[0], &t)))
	return 0;
    if (t->size == 2352)
	memcpy (buf, s, 2352);
    else {
	memcpy (buf + 16, s + t->skip, 2048);
	encode_l2 (buf, sector + 150);
    }
    return 1;
}

int cdimage_play (int start, int end)
{
    return play_lsn (start, end);
}

void cdimage_pause (int on)
{
    pause_audio (0, on);
}

void cdimage_stop (void)
{
    stop_audio (0);
}

int cdimage_status (void)
{
    return status_play ? status_play : CDIMAGE_STOPPED;
}

int cdimage_position (void)
{
    return play_pos;
}

void cdimage_volume (int percent)
{
    play_volume = percent;
}

/* Without sound output the music has to go on, too */
void cdimage_vsync (void)
{
    static int rest;

    if (mixed > 0)
	mixed--;
    if (!playing || paused || mixed)
	return;
    for (rest += 75; rest >= vblank_hz; rest -= vblank_hz)
	if (++play_pos >= play_end) {
	    playing     = 0;
	    status_play = CDIMAGE_FINISHED;
	    return;
	}
}

static uae_u8 bcd (int v)
{
    return ((v / 10) << 4) | (v % 10);
}

void cdimage_subq (int sector, uae_u8 *q)
{
    const struct track *t;
    int i, j, rel, crc = 0;

    memset (q, 0, 12);
    if (!track_count)
	return;
    t   = find_track (sector);
    rel = sector >= t->start ? sector - t->start : t->start - sector;
    q[0] = 1 | (t->audio ? 0 : 0x40);
    q[1] = bcd (t - tracks + 1);
    q[2] = sector >= t->start;
    put_msf (q + 3, rel);
    put_msf (q + 7, sector + 150);
    for (i = 3; i < 10; i++)
	q[i] = bcd (q[i]);
    for (i = 0; i < 10; i++)
	for (crc ^= q[i] << 8, j = 0; j < 8; j++)
	    crc = (crc << 1) ^ (crc & 0x8000 ? 0x11021 : 0);
    q[10] = ~crc >> 8;
    q[11] = ~crc;
}

/***************************************************************************
 * SCSI, for uaescsi.device
 */

static uae_u32 get32 (const uae_u8 *p)
{
    return (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

static void put32 (uae_u8 *p, uae_u32 v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

/* TOC in format 0 or 1 */
static int short_toc (uae_u8 *out, int msf, int first, int format)
{
    uae_u8 *p = out + 4;
    int i;

    if (format == 1)
	first = 1;
    for (i = first < 1 ? 1 : first; i <= track_count + 1; i++) {
	const struct track *t = &tracks[i <= track_count ? i - 1 : track_count - 1];
	int at = i <= track_count ? t->start : leadout;

	if (format == 1 && i > 1)
	    break;
	if (first == 0xaa && i == 0xaa)
	    at = leadout;
	memset (p, 0, 8);
	p[1] = 0x10 | (t->audio ? 0 : 4);
	p[2] = i <= track_count ? i : 0xaa;
	if (msf)
	    put_msf (p + 5, at + 150);
	else
	    put32 (p + 4, at);
	p += 8;
    }
    out[0] = (p - out - 2) >> 8;
    out[1] = p - out - 2;
    out[2] = 1;
    out[3] = format == 1 ? 1 : track_count;
    return p - out;
}

/* Returns the length of the answer, or -(sense key << 16 | code << 8 | qualifier).
 * READ is done by the caller. */
#define SENSE(key, asc) (-(((key) << 16) | ((asc) << 8)))
#define NO_DISC     SENSE (2, 0x3a)
#define BAD_ADDRESS SENSE (5, 0x21)
#define BAD_FIELD   SENSE (5, 0x24)
#define BAD_COMMAND SENSE (5, 0x20)
#define NOT_AUDIO   SENSE (5, 0x64)

static uae_u8 last_sense[18];
static int    seen_id;

static int scsi_command (const uae_u8 *cmd, uae_u8 *out, int *read_from, int *read_count)
{
    const uae_u8 *p;
    int n;

    *read_count = 0;
    if (cmd[0] != 0x12 && cmd[0] != 0x03) {
	check_image ();
	if (seen_id != change_id) {
	    seen_id = change_id;
	    return track_count ? SENSE (6, 0x28) : NO_DISC;	/* the disc has changed */
	}
    }
    switch (cmd[0]) {
	case 0x00:	/* TEST UNIT READY */
	    return track_count ? 0 : NO_DISC;
	case 0x03:	/* REQUEST SENSE */
	    memcpy (out, last_sense, 18);
	    memset (last_sense, 0, 18);
	    last_sense[0] = 0x70;
	    last_sense[7] = 10;
	    return 18;
	case 0x12:	/* INQUIRY */
	    memset (out, 0, 36);
	    out[0] = 5;
	    out[1] = 0x80;
	    out[2] = out[3] = 2;
	    out[4] = 31;
	    memcpy (out + 8, "UAE     CD IMAGE        1.0 ", 28);
	    return 36;
	case 0x1b:	/* START STOP UNIT */
	    if (!(cmd[4] & 1))
		stop_audio (0);
	    return 0;
	case 0x1e:	/* PREVENT ALLOW MEDIUM REMOVAL */
	case 0x2b:	/* SEEK */
	case 0x0b:
	case 0x01:
	case 0xbb:	/* SET CD SPEED */
	    return 0;
	case 0x15:	/* MODE SELECT */
	case 0x55:
	    return 0;
	case 0x1a:	/* MODE SENSE */
	case 0x5a: {
	    int ten = cmd[0] == 0x5a, page = cmd[2] & 0x3f, head = ten ? 8 : 4;

	    memset (out, 0, 64);
	    p = 0;
	    n = head;
	    if (!(cmd[1] & 8)) {	/* block descriptor */
		out[head - 1] = 8;
		put32 (out + n + 4, 2048);
		n += 8;
	    }
	    if (page == 0x0e || page == 0x3f) {
		static const uae_u8 audio[16] = { 0x0e, 14, 4, 0, 0, 0, 0, 0, 1, 255, 2, 255 };
		memcpy (out + n, audio, 16);
		n += 16;
	    }
	    if (page == 0x2a || page == 0x3f) {
		out[n]     = 0x2a;
		out[n + 1] = 18;
		out[n + 4] = 0x71;
		out[n + 5] = 0x63;
		out[n + 6] = 0x29;
		n += 20;
	    }
	    if (ten)
		out[1] = n - 2;
	    else
		out[0] = n - 1;
	    return n;
	}
	case 0x25:	/* READ CAPACITY */
	    if (!track_count)
		return NO_DISC;
	    put32 (out, leadout - 1);
	    put32 (out + 4, 2048);
	    return 8;
	case 0x08:	/* READ */
	    *read_from  = ((cmd[1] & 31) << 16) | (cmd[2] << 8) | cmd[3];
	    *read_count = cmd[4] ? cmd[4] : 256;
	    return track_count ? 0 : NO_DISC;
	case 0x28:
	    *read_from  = get32 (cmd + 2);
	    *read_count = (cmd[7] << 8) | cmd[8];
	    return track_count ? 0 : NO_DISC;
	case 0xa8:
	    *read_from  = get32 (cmd + 2);
	    *read_count = get32 (cmd + 6);
	    return track_count ? 0 : NO_DISC;
	case 0x42:	/* READ SUB-CHANNEL */
	    if (!track_count)
		return NO_DISC;
	    p = read_qcode (0);
	    memcpy (out, p, 16);
	    if (!(cmd[1] & 2)) {
		const struct track *t = find_track (play_pos);
		put32 (out + 8, play_pos);
		put32 (out + 12, play_pos - t->start);
	    }
	    if (status_play == 0x13)
		status_play = 0x15;	/* completed is told once */
	    return 16;
	case 0x43:	/* READ TOC */
	    if (!track_count)
		return NO_DISC;
	    n = cmd[2] & 15;
	    if (!n)
		n = cmd[9] >> 6;
	    if (n == 2) {
		p = read_toc (0);
		n = ((p[0] << 8) | p[1]) + 2;
		memcpy (out, p, n);
		return n;
	    }
	    return n > 2 ? BAD_FIELD : short_toc (out, cmd[1] & 2, cmd[6], n);
	case 0x45:	/* PLAY AUDIO */
	    n = get32 (cmd + 2);
	    return play_lsn (n, n + ((cmd[7] << 8) | cmd[8])) ? 0 : NOT_AUDIO;
	case 0xa5:
	    n = get32 (cmd + 2);
	    return play_lsn (n, n + get32 (cmd + 6)) ? 0 : NOT_AUDIO;
	case 0x47:	/* PLAY AUDIO MSF */
	    return play_audio (0, get32 (cmd + 2) & 0xffffff, get32 (cmd + 5) & 0xffffff, 0) ? 0 : NOT_AUDIO;
	case 0x48: {	/* PLAY AUDIO TRACK INDEX */
	    int a = cmd[4], b = cmd[7];

	    if (a < 1 || a > track_count)
		return BAD_FIELD;
	    if (b > track_count)
		b = track_count;
	    return play_lsn (tracks[a - 1].start, tracks[b - 1].end) ? 0 : NOT_AUDIO;
	}
	case 0x4b:	/* PAUSE RESUME */
	    pause_audio (0, !(cmd[8] & 1));
	    return 0;
	case 0x4e:	/* STOP */
	    stop_audio (0);
	    return 0;
    }
    return BAD_COMMAND;
}

/* request is a struct SCSICmd of the emulated Amiga */
static int exec_direct (int unit, uaecptr request)
{
    static uae_u8 out[4 + (MAX_TRACKS + 3) * 11 + 100];
    uaecptr data  = get_long (request);
    uae_u32 room  = get_long (request + 4);
    uaecptr cmdp  = get_long (request + 12);
    int     len   = get_word (request + 16), flags = get_byte (request + 20);
    uaecptr sense = get_long (request + 22);
    int     sense_len = get_word (request + 26);
    uae_u8  cmd[16];
    int     i, n, from, count;
    uae_u32 done = 0;

    memset (cmd, 0, sizeof cmd);
    for (i = 0; i < len && i < 16; i++)
	cmd[i] = get_byte (cmdp + i);
    n = scsi_command (cmd, out, &from, &count);
    if (n > 0) {
	/* the allocation length of the command */
	int max = cmd[0] < 0x20 ? cmd[4] : cmd[0] == 0x25 ? 8 : (cmd[7] << 8) | cmd[8];
	if (n > max)
	    n = max;
	for (i = 0; i < n && done < room; i++)
	    put_byte (data + done++, out[i]);
    }
    for (; count > 0 && n >= 0; count--, from++) {
	const uae_u8 *s = from < leadout ? read_sector (unit, from) : 0;

	if (!s) {
	    n = BAD_ADDRESS;
	    break;
	}
	if (room - done < 2048)
	    break;
	if (valid_address (data + done, 2048))
	    memcpy (get_real_address (data + done), s, 2048);
	else
	    for (i = 0; i < 2048; i++)
		put_byte (data + done + i, s[i]);
	done += 2048;
    }

    put_long (request + 8, done);
    put_word (request + 18, len);
    put_word (request + 28, 0);
    if (n >= 0) {
	put_byte (request + 21, 0);
	return 0;
    }
    n = -n;
    memset (last_sense, 0, sizeof last_sense);
    last_sense[0]  = 0x70;
    last_sense[2]  = n >> 16;
    last_sense[7]  = 10;
    last_sense[12] = n >> 8;
    last_sense[13] = n;
    put_byte (request + 21, 2);		/* check condition */
    if ((flags & 6) && sense) {		/* autosense, new or old */
	if (sense_len > 18 || sense_len == 0)
	    sense_len = 18;
	for (i = 0; i < sense_len; i++)
	    put_byte (sense + i, last_sense[i]);
	put_word (request + 28, sense_len);
    }
    return 45;				/* HFERR_BadStatus */
}

static const uae_u8 *exec_out (int unit, const uae_u8 *cmd, int len)
{
    return 0;	/* blkdev.c uses the functions above */
}

static const uae_u8 *exec_in (int unit, const uae_u8 *cmd, int len, int *outlen)
{
    return 0;
}

static int is_atapi (int unit)
{
    return 0;
}

struct device_functions devicefunc_image = {
    open_bus, close_bus, open_device, close_device, device_info,
    exec_out, exec_in, exec_direct,
    pause_audio, stop_audio, play_audio, read_qcode, read_toc, read_sector, 0,
    is_atapi, 0, 0
};
