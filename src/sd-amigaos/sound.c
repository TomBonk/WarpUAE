/* Modified for WarpUAE, 2026-12-29 to 2026-12-30. See the git log or CHANGES-WarpUAE. */
 /*
  * UAE - The Un*x Amiga Emulator
  *
  * Support for AHI sound: either through ahi.device, unit 0 (the user's AHI
  * settings), or in the audio mode chosen in the GUI (option ahi.mode).
  *
  * Copyright 1996, 1997, 1998 Samuel Devulder, Holger Jakob (AHI).
  * Copyright 2004-2007 Richard Drummond
  *
  * The emulator is never blocked. Samples are written straight into the buffer
  * of the next request. At most two requests are at AHI, the second one linked
  * to the first (with a longer chain AHI 4 simply stops). When one of them is
  * done and at least min_len samples are there, they are sent. Whether AHI is
  * done is seen in memory: on WarpOS every OS call is a round trip to the 68k.
  *
  * Some drivers mix far ahead in large blocks (some 100 ms were seen). A request
  * must not be shorter than such a block, or AHI runs out of samples within it.
  * So target, and min_len with it, grows each time AHI has nothing to do.
  *
  * Emulator and sound card have different clocks. The playback frequency of each
  * request is therefore moved by a fraction of a percent, depending on how much
  * was queued lately, so that the queue neither dries up nor grows. If a card
  * plays at quite another speed than AHI thinks, this is measured and corrected.
  *
  * With a chosen mode the hardware is allocated with AHI_AllocAudio(). A hook,
  * which AHI calls when a sound has started, queues the next one: 10 ms of the
  * current request, the next request, or silence. (AHI wants to know at the start
  * of a sound what comes next. With whole requests that would be far too early.)
  * The rest of the code sees no difference: again there are requests which are
  * sent and done, and the first of two is done when the second one starts. Only
  * there may be many of them, so what the emulator makes is sent once per frame,
  * and the queue can be much shorter.
  */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "gensound.h"
#include "cdimage.h"
#include "sleep.h"
#include "custom.h"
#include "events.h"

#ifdef DRIVESOUND
# include "driveclick.h"
#endif

#include "sounddep/sound.h"

#include <exec/memory.h>
#include <exec/errors.h>
#include <devices/ahi.h>
#include <proto/exec.h>
#include <utility/hooks.h>
#include <proto/ahi.h>
#ifdef __WARPOS__
# include <powerpc/powerpc.h>
# include <powerpc/powerpc_protos.h>
#endif

#define REQS        3		/* ahi.device: two at AHI, one being filled */
#define MODE_REQS   24		/* with a chosen mode */
#define CHUNK_MS    10
#define MIN_LATENCY 40		/* shortest queue in ms */
#define MAX_LATENCY 440
#define BUFFER_MS   1000
#define MEASURE     8		/* seconds */
#define MAX_GAP     35		/* ms between two polls */
#define MODE_BUFFER_MS 600
/* What is queued on average, if the option sound_latency (in ms) is 0 */
#define AUTO_LATENCY      350
#define MODE_AUTO_LATENCY 100

/* The structure is shared with 68k code */
typedef char ahirequest_size_check[sizeof (struct AHIRequest) == 80 ? 1 : -1];

static struct MsgPort    *port;
static struct AHIRequest *req[REQS];
static ULONG              req_freq[MODE_REQS];
static unsigned char     *mem;
static int                is_open;

struct Library *AHIBase;	/* only used with a chosen mode */

/* The chosen mode, as in the option ahi.mode=<id>,<mixing frequency>,<name>.
 * AHI_DEFAULT_ID is ahi.device, unit 0. */
static ULONG mode_id = AHI_DEFAULT_ID, mode_freq;
static char  mode_name[128];
static int   mode_changed;

/* Shared with the hook, which is 68k code: do not change without hook_68k.
 * Counters only ever grow; ready is written here, the others by the hook. */
struct slot {
    struct slot *next;
    ULONG        offset, length, freq;
};
static struct {
    struct Library *base;
    ULONG           ready;	/* requests sent */
    ULONG           taken;	/* requests begun */
    ULONG           done;	/* requests played */
    ULONG           ended;	/* requests whose last piece was queued */
    ULONG           last;	/* what was queued last is such a piece */
    struct slot    *next;
    ULONG           silence_offset, silence_length;
    ULONG           piece;	/* the longest piece */
    ULONG           offset, left;	/* rest of the current request */
    struct slot     slot[MODE_REQS];
} volatile shared;
static struct Hook          hook;
static struct AHIAudioCtrl *ctrl;	/* 0: ahi.device is used */
static ULONG                collected;

/*	movem.l	d2-d4/a3/a6,-(sp)
 *	move.l	16(a0),a3	| h_Data = shared
 *	move.l	(a3),a6		| AHIBase
 *	move.l	16(a3),d0	| what was queued last has just started, so all
 *	sub.l	20(a3),d0	| requests which ended before it are done
 *	move.l	d0,12(a3)
 *	clr.l	20(a3)
 *	tst.l	44(a3)		| more of the current request?
 *	bne	2f
 *	move.l	8(a3),d0	| is there another one?
 *	cmp.l	4(a3),d0
 *	bne	1f
 *	move.l	28(a3),d2	| no, silence
 *	move.l	32(a3),d3
 *	bra	4f
 * 1:	addq.l	#1,8(a3)
 *	move.l	24(a3),a0
 *	move.l	(a0)+,24(a3)
 *	move.l	(a0)+,40(a3)
 *	move.l	(a0)+,44(a3)
 *	move.l	(a0),d1
 *	moveq	#0,d0
 *	moveq	#0,d2
 *	jsr	-72(a6)		| AHI_SetFreq (0, freq, ctrl, 0)
 * 2:	move.l	40(a3),d2
 *	move.l	36(a3),d3
 *	cmp.l	44(a3),d3
 *	bcs	3f
 *	move.l	44(a3),d3	| the last piece
 *	addq.l	#1,16(a3)
 *	moveq	#1,d0
 *	move.l	d0,20(a3)
 * 3:	add.l	d3,40(a3)
 *	sub.l	d3,44(a3)
 * 4:	moveq	#0,d0
 *	moveq	#0,d1
 *	moveq	#0,d4
 *	jsr	-78(a6)		| AHI_SetSound (0, 0, d2, d3, ctrl, 0)
 *	movem.l	(sp)+,d2-d4/a3/a6
 *	moveq	#0,d0
 *	rts
 */
static const UWORD hook_68k[] __attribute__ ((aligned (4))) = {
    0x48e7, 0x3812, 0x2668, 0x0010, 0x2c53, 0x202b, 0x0010, 0x90ab,
    0x0014, 0x2740, 0x000c, 0x42ab, 0x0014, 0x4aab, 0x002c, 0x6632,
    0x202b, 0x0008, 0xb0ab, 0x0004, 0x660a, 0x242b, 0x001c, 0x262b,
    0x0020, 0x6042, 0x52ab, 0x0008, 0x206b, 0x0018, 0x2758, 0x0018,
    0x2758, 0x0028, 0x2758, 0x002c, 0x2210, 0x7000, 0x7400, 0x4eae,
    0xffb8, 0x242b, 0x0028, 0x262b, 0x0024, 0xb6ab, 0x002c, 0x650e,
    0x262b, 0x002c, 0x52ab, 0x0010, 0x7001, 0x2740, 0x0014, 0xd7ab,
    0x0028, 0x97ab, 0x002c, 0x7000, 0x7200, 0x7800, 0x4eae, 0xffb2,
    0x4cdf, 0x481c, 0x7000, 0x4e75
};

/* All lengths are in frames (one sample for each channel) */
static int frame_size, buf_len, min_len;
static int target;		/* frames to have in the queue */
static int reqs, max_sent;
static int len[MODE_REQS];
static int filling;		/* request being filled ... */
static int sent;		/* ... and the ones before it which are at AHI */
static int level;		/* average number of frames queued */
static int base_freq;		/* what AHI is told, without fine tuning */
static int paused;
static int was_paused;		/* the queue is allowed to run dry */

static frame_time_t last_poll, last_send, started;
static int          busy;		/* AHI had work since the last end of a request */
static double       meas_played, meas_time;	/* seconds */
static int          meas_freq;		/* what the last measurement said, or 0 */
static double       trim;		/* correction of the frequency */
static int          trace_polls;
static int          polls, last_late, worst;
static unsigned int stat_sent, stat_empty, stat_dropped, stat_errors, stat_stuck;

uae_u16 *sndbuffer;		/* start of the current chunk */
uae_u16 *sndbufpt;
int sndbufsize;			/* bytes in a chunk */

extern void (*sound_poll_hook) (void);

/* To find faults: everything which is sent to AHI is kept in memory, and written
 * to a WAV file at the end (option ahi.record=<file>, at most RECORD_SECS). */
#define RECORD_SECS 120
static char           rec_name[256];
static unsigned char *rec_mem;
static unsigned long  rec_len, rec_size;

#define REQ(n)    (((n) + reqs) % reqs)
#define BUFFER(n) (mem + (n) * buf_len * frame_size)
#define DONE(io)  (((volatile struct Node *) &(io)->ahir_Std.io_Message.mn_Node)->ln_Type == NT_REPLYMSG)
#define TICKS(a,b) ((uae_u32) (a) - (uae_u32) (b))
#define TICKS_PER_MS ((uae_u32) uae_gethrtimebase () / 1000)

int setup_sound (void)
{
    sound_available = 1;
    return 1;
}

static int waiting (void)
{
    return ((unsigned char *) sndbufpt - BUFFER (filling)) / frame_size;
}

/* Frames which are still to be played */
static int queued (void)
{
    int i, n = 0;

    if (sent) {
	/* The oldest one was started when the one before it was done */
	int first  = len[REQ (filling - sent)];
	int passed = TICKS (uae_gethrtime (), started) / TICKS_PER_MS * base_freq / 1000;

	n = passed < first ? first - passed : 0;
	for (i = 1; i < sent; i++)
	    n += len[REQ (filling - i)];
    }
    return n + waiting ();
}

/* The card's real speed: compares the length of what was played, as AHI sees it,
 * with the time it took. Only counts from the end of one request to the end of
 * the next, so it does not matter when AHI ran out of samples in between.
 * An end which was seen late (the emulator hung for a while, e.g. on a slow disk)
 * says nothing, so everything is thrown away then. A new speed is only believed
 * when two measurements in a row agree, and it is taken back in the same way. */
static void measure (double length, frame_time_t now)
{
    if (busy) {
	double speed;

	meas_played += length;
	meas_time   += TICKS (now, started) / (1000.0 * TICKS_PER_MS);
	if (meas_time < MEASURE)
	    return;
	speed = meas_played / meas_time;
	if (speed > 0.4 && speed < 2.5) {
	    int freq = currprefs.sound_freq;

	    if (speed < 0.95 || speed > 1.05)
		freq = (int) (freq / speed);
	    if (abs (freq - base_freq) <= base_freq / 40)
		meas_freq = 0;
	    else if (!meas_freq || abs (freq - meas_freq) > freq / 40)
		meas_freq = freq;
	    else {
		base_freq = freq;
		meas_freq = 0;
		trim      = 0;
		write_log ("AHI plays at %d%% of the requested speed, now asking for %d Hz\n",
			   (int) (speed * 100 + 0.5), base_freq);
	    }
	}
	meas_played = meas_time = 0;
    }
}

/* Take back what was played */
static void collect (int gap)
{
    int done = 0;
    double length = 0;

    while (sent) {
	int n = REQ (filling - sent);
	struct AHIRequest *io = req[n];

	if (ctrl) {
	    if (shared.done == collected)
		break;
	    collected++;
	} else {
	    if (!DONE (io))
		break;
	    /* does not wait, only takes the message off the port */
	    if (WaitIO ((struct IORequest *) io) && !stat_errors++)
		write_log ("AHI: write error %d\n", io->ahir_Std.io_Error);
	}
	length += len[n] / (double) req_freq[n];
	sent--;
	done++;
    }
    if (done) {
	frame_time_t now = uae_gethrtime ();
	if (gap > MAX_GAP)
	    meas_played = meas_time = 0;
	else
	    measure (length, now);
	started = now;
	busy    = sent > 0 && gap <= MAX_GAP;
    }
    /* How many requests are finished in each frame? Shows the driver's blocks. */
    if (trace_polls && trace_polls <= 100) {
	static char line[101];

	line[trace_polls++ - 1] = !done ? '.' : done > 9 ? '+' : '0' + done;
	if (trace_polls > 100)
	    write_log ("sound: requests done per frame: %s\n", line);
    }
}

static void put_le (unsigned char *p, unsigned long v, int n)
{
    while (n--) {
	*p++ = v;
	v >>= 8;
    }
}

static void record_start (void)
{
    if (rec_name[0] && !rec_mem) {
	rec_len  = 0;
	rec_size = (unsigned long) RECORD_SECS * currprefs.sound_freq * frame_size;
	rec_mem  = malloc (rec_size);
	write_log (rec_mem ? "sound: recording to %s\n" : "sound: no memory to record to %s\n", rec_name);
    }
}

static void record (const unsigned char *data, unsigned long n)
{
    if (n > rec_size - rec_len)
	n = rec_size - rec_len;
    memcpy (rec_mem + rec_len, data, n);
    rec_len += n;
}

static void record_end (void)
{
    unsigned char head[44];
    unsigned long i;
    FILE *f = fopen (rec_name, "wb");
    int ok  = 0;

    if (f) {
	memcpy (head, "RIFF....WAVEfmt ", 16);
	put_le (head + 4, rec_len + 36, 4);
	put_le (head + 16, 16, 4);
	put_le (head + 20, 1, 2);
	put_le (head + 22, frame_size / 2, 2);
	put_le (head + 24, currprefs.sound_freq, 4);
	put_le (head + 28, currprefs.sound_freq * frame_size, 4);
	put_le (head + 32, frame_size, 2);
	put_le (head + 34, 16, 2);
	memcpy (head + 36, "data", 4);
	put_le (head + 40, rec_len, 4);
	for (i = 0; i < rec_len; i += 2) {
	    unsigned char c = rec_mem[i];
	    rec_mem[i]     = rec_mem[i + 1];
	    rec_mem[i + 1] = c;
	}
	ok = fwrite (head, 1, 44, f) == 44 && fwrite (rec_mem, 1, rec_len, f) == rec_len;
	if (fclose (f))
	    ok = 0;
    }
    write_log ("sound: %lu bytes recorded, %s\n", rec_len, ok ? "saved" : "but not saved");
    free (rec_mem);
    rec_mem = 0;
}

static void send (void)
{
    struct AHIRequest *io = req[filling];
    frame_time_t now = uae_gethrtime ();
    double d         = (level - target) / (target * 4 / 7.0);
    double secs      = TICKS (now, last_send) / (1000.0 * TICKS_PER_MS);
    int freq;

    /* Keep the queue at its length: a little at once, the rest slowly */
    if (d > 1)
	d = 1;
    if (secs < 1)
	trim += d * secs * 0.001;
    if (trim > 0.03)
	trim = 0.03;
    if (trim < -0.03)
	trim = -0.03;
    freq      = (int) (base_freq * (1 + trim + d * 0.02));
    last_send = now;

    len[filling] = waiting ();
    if (rec_mem)
	record (BUFFER (filling), len[filling] * frame_size);
#ifdef __WARPOS__
    SetCache (CACHE_DCACHEFLUSH, BUFFER (filling), len[filling] * frame_size);
#endif
    req_freq[filling] = freq;
    if (!sent)
	started = now;
    if (ctrl) {
	volatile struct slot *sl = &shared.slot[filling];

	sl->offset = filling * buf_len;
	sl->length = len[filling];
	sl->freq   = freq;
#ifdef __PPC__
	__asm__ __volatile__ ("sync" : : : "memory");
#endif
	shared.ready++;
    } else {
	io->ahir_Std.io_Message.mn_Node.ln_Type = NT_MESSAGE;
	io->ahir_Std.io_Message.mn_Node.ln_Pri  = 0;
	io->ahir_Std.io_Command = CMD_WRITE;
	io->ahir_Std.io_Flags   = 0;
	io->ahir_Std.io_Data    = BUFFER (filling);
	io->ahir_Std.io_Length  = len[filling] * frame_size;
	io->ahir_Std.io_Offset  = 0;
	io->ahir_Frequency      = freq;
	io->ahir_Type           = frame_size == 4 ? AHIST_S16S : AHIST_M16S;
	io->ahir_Volume         = 0x10000;
	io->ahir_Position       = 0x8000;
	io->ahir_Link           = sent ? req[REQ (filling - 1)] : 0;
	SendIO ((struct IORequest *) io);
    }
    sent++;
    stat_sent++;
    filling   = REQ (filling + 1);
    sndbuffer = sndbufpt = (uae_u16 *) BUFFER (filling);
}

/* ahi.device needs long requests. With a chosen mode there is one per frame. */
static void set_min_len (void)
{
    min_len = reqs == MODE_REQS ? currprefs.sound_freq * CHUNK_MS / 1000 : target * 4 / 7;
}

/* What to have in the queue at the start */
static int start_len (void)
{
    return reqs == MODE_REQS ? target + target / 4 : 2 * min_len;
}

/* AHI has nothing to do: start, or something took too long */
static void restart (int late)
{
    int n = waiting (), silence;
    /* What the emulator is going to catch up at once, see vsync_handler() */
    int debt = (int) (uae_gethrtime () - vsyncmintime) / (int) TICKS_PER_MS + 20;

    if (debt < 0 || !stat_empty)
	debt = 0;
    if (debt > 160)
	debt = 160;
    if (stat_empty && !was_paused)
	write_log ("sound: ran dry at %d s, waiting %d ms, emulator %d ms late, worst frame %d ms\n",
		   polls / 50, n * 1000 / currprefs.sound_freq, debt, worst);

    if (stat_empty++ && !was_paused && !late) {
	/* Not our fault, so its blocks must be longer than we thought */
	int max = currprefs.sound_freq * MAX_LATENCY / 1000;

	if (target < max) {
	    target += target / 4;
	    if (target > max)
		target = max;
	    set_min_len ();
	    write_log ("AHI ran out of samples, now queueing %d ms\n",
		       target * 1000 / currprefs.sound_freq);
	}
    }
    was_paused = 0;

    /* Silence in front, so that the next request has the time to come */
    silence = start_len () - n - debt * (currprefs.sound_freq / 1000);
    if (silence > 0) {
	memmove (BUFFER (filling) + silence * frame_size, BUFFER (filling), n * frame_size);
	memset (BUFFER (filling), 0, silence * frame_size);
	sndbufpt = (uae_u16 *) (BUFFER (filling) + (n + silence) * frame_size);
    }
    level = start_len ();
}

/* Called once per frame. All samples so far are complete frames. */
static void sound_poll (void)
{
    frame_time_t now = uae_gethrtime ();
    int late, gap;

    if (!is_open)
	return;
    if (mode_changed) {
	close_sound ();
	init_sound ();
	return;
    }
    polls++;
    gap = TICKS (now, last_poll) / TICKS_PER_MS;
    if (gap > worst)
	worst = gap;
    if (gap > MAX_GAP)
	last_late = polls;
    late      = polls - last_late < 50;		/* within the last second */
    last_poll = now;

    collect (gap);
    if (paused || !waiting ())
	return;
    if (sent && !stat_stuck && TICKS (now, started) > TICKS_PER_MS * 3000) {
	stat_stuck = 1;
	write_log ("AHI has not finished a request for 3 seconds\n");
    }
    level += (queued () - level) / 32;
    if (!sent) {
	restart (late);
	send ();
	if (!trace_polls)
	    trace_polls = 1;
    } else if (sent < max_sent && waiting () >= min_len)
	send ();

    if (polls % 500 == 0) {
	write_log ("sound: %d s, %u sent, ran dry %u, dropped %u, queue %d of %d ms, %d Hz %+.2f%%, worst frame %d ms\n",
		   polls / 50, stat_sent, stat_empty, stat_dropped,
		   level * 1000 / currprefs.sound_freq, target * 1000 / currprefs.sound_freq,
		   base_freq, trim * 100, worst);
	worst = 0;
    }
}

/* sound_volume is an attenuation: 0 is full volume, 100 is silence */
static void apply_volume (uae_s16 *p, int n)
{
    int mul;

    if (currprefs.sound_volume <= 0)
	return;
    mul = currprefs.sound_volume >= 100 ? 0 : (100 - currprefs.sound_volume) * 65536 / 100;
    for (; n > 0; n--, p++)
	*p = (*p * mul) >> 16;
}

/* A chunk is full */
void flush_sound_buffer (void)
{
    if (!is_open) {
	sndbufpt = sndbuffer;
	return;
    }
#ifdef DRIVESOUND
    driveclick_mix ((uae_s16 *) sndbuffer, sndbufsize >> 1);
#endif
#ifdef SCSIEMU_IMAGE
    cdimage_mix ((uae_s16 *) sndbuffer, sndbufsize / frame_size, frame_size == 4, currprefs.sound_freq);
#endif
    apply_volume ((uae_s16 *) sndbuffer, sndbufsize >> 1);
    if (queued () > 3 * target || waiting () + 2 * min_len + sndbufsize / frame_size > buf_len) {
	/* Far too much waiting: the card is slow. Drop this chunk. */
	stat_dropped++;
	sndbufpt = sndbuffer;
    } else
	sndbuffer = sndbufpt;
}

static void close_mode (void)
{
    if (ctrl) {
	AHI_ControlAudio (ctrl, AHIC_Play, FALSE, TAG_DONE);
	AHI_FreeAudio (ctrl);
	ctrl = 0;
    }
}

/* The buffers for one of the two ways to play */
static int alloc_buffers (int with_mode)
{
    int rate = currprefs.sound_freq, latency = currprefs.sound_latency;

    if (latency <= 0)
	latency = with_mode ? MODE_AUTO_LATENCY : AUTO_LATENCY;
    if (latency < MIN_LATENCY)
	latency = MIN_LATENCY;
    if (latency > MAX_LATENCY)
	latency = MAX_LATENCY;

    reqs     = with_mode ? MODE_REQS : REQS;
    max_sent = reqs - 1;
    buf_len  = rate * (with_mode ? MODE_BUFFER_MS : BUFFER_MS) / 1000;
    target   = rate * latency / 1000;
    set_min_len ();

    if (mem)
	FreeVec (mem);
    mem = AllocVec ((reqs * buf_len + rate * CHUNK_MS / 1000) * frame_size, MEMF_PUBLIC | MEMF_CLEAR);
    return mem != 0;
}

/* Allocate the hardware in the chosen mode */
static int open_mode (void)
{
    struct AHISampleInfo info;
    ULONG mix = 0, stereo = FALSE, panning = TRUE;
    int i, silence = currprefs.sound_freq * CHUNK_MS / 1000;

    if (!alloc_buffers (1))
	return 0;
    if (OpenDevice ((STRPTR) AHINAME, AHI_NO_UNIT, (struct IORequest *) req[0], 0)) {
	write_log ("Cannot open %s, error %d\n", AHINAME, req[0]->ahir_Std.io_Error);
	return 0;
    }
    AHIBase = (struct Library *) req[0]->ahir_Std.io_Device;

    memset ((void *) &shared, 0, sizeof shared);
    shared.base = AHIBase;
    for (i = 0; i < reqs; i++)
	shared.slot[i].next = (struct slot *) &shared.slot[REQ (i + 1)];
    shared.next           = (struct slot *) &shared.slot[0];
    shared.silence_offset = reqs * buf_len;	/* mem has room for it */
    shared.silence_length = silence;
    shared.piece          = silence;
    collected             = 0;

    memset (&hook, 0, sizeof hook);
    hook.h_Entry = (void *) hook_68k;
    hook.h_Data  = (APTR) &shared;

    /* Without panning a channel is heard on one side only. The GUI does not
     * offer such modes ("stereo" instead of "stereo++"). */
    AHI_GetAudioAttrs (mode_id, 0, AHIDB_Stereo, (ULONG) &stereo, AHIDB_Panning, (ULONG) &panning, TAG_DONE);
    if (stereo && !panning)
	write_log ("This AHI mode has no panning\n");
    else
	ctrl = AHI_AllocAudio (AHIA_AudioID,   mode_id,
			   AHIA_MixFreq,   mode_freq,
			   AHIA_Channels,  1,
			   AHIA_Sounds,    1,
			   AHIA_SoundFunc, (ULONG) &hook,
			   TAG_DONE);
    if (ctrl) {
	info.ahisi_Type    = frame_size == 4 ? AHIST_S16S : AHIST_M16S;
	info.ahisi_Address = mem;
	info.ahisi_Length  = reqs * buf_len + silence;
#ifdef __WARPOS__
	SetCache (CACHE_DCACHEFLUSH, mem, (reqs * buf_len + silence) * frame_size);
#endif
	if (AHI_LoadSound (0, AHIST_DYNAMICSAMPLE, &info, ctrl) == AHIE_OK
	 && AHI_ControlAudio (ctrl, AHIC_Play, TRUE, TAG_DONE) == AHIE_OK) {
	    AHI_ControlAudio (ctrl, AHIC_MixFreq_Query, (ULONG) &mix, TAG_DONE);
	    AHI_SetFreq (0, currprefs.sound_freq, ctrl, AHISF_IMM);
	    AHI_SetVol (0, 0x10000, 0x8000, ctrl, AHISF_IMM);
	    AHI_SetSound (0, 0, shared.silence_offset, silence, ctrl, AHISF_IMM);
	    write_log ("AHI mode 0x%08lx %s, mixing at %lu Hz\n",
		       (unsigned long) mode_id, mode_name, (unsigned long) mix);
	    return 1;
	}
	close_mode ();
    }
    write_log ("Cannot use AHI mode 0x%08lx %s\n", (unsigned long) mode_id, mode_name);
    CloseDevice ((struct IORequest *) req[0]);
    AHIBase = 0;
    return 0;
}

int init_sound (void)
{
    static int have_atexit;
    int i, rate;

    if (is_open)
	return 1;
    if (!have_atexit) {
	have_atexit = 1;
	atexit (close_sound);
    }

    if (currprefs.sound_freq < 4000 || currprefs.sound_freq > 96000) {
	write_log ("Can't use sound with desired frequency %d Hz\n", currprefs.sound_freq);
	changed_prefs.sound_freq = currprefs.sound_freq = DEFAULT_SOUND_FREQ;
    }
    rate    = currprefs.sound_freq;
    frame_size = currprefs.sound_stereo ? 4 : 2;
    sndbufsize = rate * CHUNK_MS / 1000 * frame_size;

    if (!(port = CreateMsgPort ()))
	goto fail;
    for (i = 0; i < REQS; i++)
	if (!(req[i] = (struct AHIRequest *) AllocVec (sizeof (struct AHIRequest), MEMF_PUBLIC | MEMF_CLEAR)))
	    goto fail;

    req[0]->ahir_Std.io_Message.mn_ReplyPort = port;
    req[0]->ahir_Std.io_Message.mn_Length    = sizeof (struct AHIRequest);
    req[0]->ahir_Version                     = 4;
    mode_changed = 0;
    if (mode_id == AHI_DEFAULT_ID || !open_mode ()) {
	if (mode_id != AHI_DEFAULT_ID)
	    write_log ("Using the mode of AHI unit 0 instead\n");
	if (!alloc_buffers (0))
	    goto fail;
	if (OpenDevice ((STRPTR) AHINAME, 0, (struct IORequest *) req[0], 0)) {
	    write_log ("Cannot open %s, error %d\n", AHINAME, req[0]->ahir_Std.io_Error);
	    goto fail;
	}
	for (i = 1; i < REQS; i++)
	    memcpy (req[i], req[0], sizeof (struct AHIRequest));
    }

    is_open    = 1;
    filling    = sent = 0;
    level      = start_len ();
    base_freq  = rate;
    busy       = meas_freq = 0;
    meas_time  = meas_played = trim = 0;
    paused     = was_paused = 0;
    last_poll  = last_send = uae_gethrtime ();
    trace_polls = polls = worst = 0;
    last_late  = -1000;
    stat_sent  = stat_empty = stat_dropped = stat_errors = stat_stuck = 0;
    sndbuffer  = sndbufpt = (uae_u16 *) BUFFER (0);

    record_start ();
    init_sound_table16 ();
    sample_handler = currprefs.sound_stereo ? sample16s_handler : sample16_handler;
    obtainedfreq    = rate;
    sound_available = 1;
    sound_poll_hook = sound_poll;

    write_log ("AHI sound: %s, %d Hz, queueing %d ms\n",
	       currprefs.sound_stereo ? "stereo" : "mono", rate, target * 1000 / rate);
#ifdef DRIVESOUND
    driveclick_init ();
#endif
    return 1;

fail:
    close_sound ();
    return 0;
}

void close_sound (void)
{
    int i;

    sound_poll_hook = 0;
    if (is_open) {
	is_open = 0;
	write_log ("AHI sound closed: %u requests, ran dry %u times, %u dropped, %u errors\n",
		   stat_sent, stat_empty, stat_dropped, stat_errors);
	if (ctrl) {
	    close_mode ();
	    AHIBase = 0;
	    sent    = 0;
	}
	/* What is at AHI ends by itself; only abort when it does not */
	for (i = 0; sent && i < 1000; i++) {
	    collect (0);
	    if (sent)
		uae_msleep (2);
	}
	while (sent) {
	    struct IORequest *io = (struct IORequest *) req[REQ (filling - 1)];
	    AbortIO (io);
	    WaitIO (io);
	    filling = REQ (filling - 1);
	    sent--;
	}
	CloseDevice ((struct IORequest *) req[0]);
    }
    for (i = 0; i < REQS; i++)
	if (req[i]) {
	    FreeVec (req[i]);
	    req[i] = 0;
	}
    if (rec_mem)
	record_end ();
    if (mem) {
	FreeVec (mem);
	mem = 0;
    }
    if (port) {
	DeleteMsgPort (port);
	port = 0;
    }
    sndbuffer = sndbufpt = 0;
}

void pause_sound (void)
{
    paused = was_paused = 1;
}

void resume_sound (void)
{
    paused    = 0;
    last_poll = uae_gethrtime ();
}

void reset_sound (void)
{
}

void sound_volume (int dir)
{
}

/*
 * Handle audio specific cfgfile options
 */
void audio_default_options (struct uae_prefs *p)
{
    mode_id = AHI_DEFAULT_ID;
}

void audio_save_options (FILE *f, const struct uae_prefs *p)
{
    if (mode_id == AHI_DEFAULT_ID)
	cfgfile_write (f, AUDIO_NAME ".mode=default\n");
    else
	cfgfile_write (f, AUDIO_NAME ".mode=0x%08lx,%lu,%s\n",
		       (unsigned long) mode_id, (unsigned long) mode_freq, mode_name);
}

/* <id>,<mixing frequency>,<name>, anything without a number is the default */
static void parse_mode (const char *value)
{
    char *end;
    ULONG id = strtoul (value, &end, 0), freq = 0;

    if (end == value)
	id = AHI_DEFAULT_ID;
    if (*end == ',')
	freq = strtoul (end + 1, &end, 0);
    if (id != mode_id || (id != AHI_DEFAULT_ID && freq != mode_freq))
	mode_changed = 1;
    mode_id   = id;
    mode_freq = freq;
    mode_name[0] = 0;
    if (*end == ',')
	strncpy (mode_name, end + 1, sizeof mode_name - 1);
}

int audio_parse_option (struct uae_prefs *p, const char *option, const char *value)
{
    if (!strcmp (option, "mode")) {
	parse_mode (value);
	return 1;
    }
    return cfgfile_string (option, value, "record", rec_name, sizeof rec_name);
}
