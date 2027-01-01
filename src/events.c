/* Modified for WarpUAE, 2026-12-29 to 2026-12-30. See the git log or CHANGES-WarpUAE. */
 /*
  * UAE - The Un*x Amiga Emulator
  *
  * Events
  * These are best for low-frequency events. Having too many of them,
  * or using them for events that occur too frequently, can cause massive
  * slowdown.
  *
  * Copyright 1995-1998 Bernd Schmidt
  * Copyright 2004-2005 Richard Drummond
  */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "events.h"
#include "custom.h"
#include "memory.h"
#include "newcpu.h"
#include "cia.h"
#include "blitter.h"
#include "disk.h"
#include "audio.h"
#include "hrtimer.h"

#ifdef JIT
/* Current time in cycles */
unsigned long currcycle;
#else
struct cycle_state *const cycle_state = &regs.cyc;
struct perf perf;
static frame_time_t frozen_since;

uae_u32 perf_part_time[PP_MAX];
static int     perf_part;
static uae_u32 perf_since;

int perf_enter (int part)
{
    uae_u32 now = (uae_u32) uae_gethrtime ();
    int     old = perf_part;

    perf_part_time[old] += now - perf_since;
    perf_since = now;
    perf_part  = part;
    return old;
}

void perf_leave (int part)
{
    perf_enter (part);
}
#endif

/* Cycles to next event pending */
unsigned long nextevent;

#ifdef JIT
/* For faster cycles handling */
signed long pissoff = 0;
#endif

struct ev eventtab[ev_max];


void init_eventtab (void)
{
    int i;

    nextevent = 0;
    set_cycles (0);

    for (i = 0; i < ev_max; i++) {
	eventtab[i].active = 0;
	eventtab[i].oldcycles = 0;
    }

    eventtab[ev_cia].handler     = CIA_handler;
    eventtab[ev_hsync].handler   = hsync_handler;
    eventtab[ev_hsync].evtime    = get_cycles () + HSYNCTIME;
    eventtab[ev_hsync].active    = 1;
    eventtab[ev_copper].handler  = copper_handler;
    eventtab[ev_copper].active   = 0;
    eventtab[ev_blitter].handler = blitter_handler;
    eventtab[ev_blitter].active  = 0;
    eventtab[ev_disk].handler    = DISK_handler;
    eventtab[ev_disk].active     = 0;
    eventtab[ev_audio].handler   = audio_evhandler;
    eventtab[ev_audio].active    = 0;

    events_schedule ();
}

/*
 * Determine next event pending
 */
void events_schedule (void)
{
    int i;

    unsigned long int mintime = 0x7fffffffL;
    unsigned long int now = get_cycles ();
    for (i = 0; i < ev_max; i++) {
	if (eventtab[i].active) {
	    unsigned long int eventtime = eventtab[i].evtime - now;
	    if (eventtime < mintime)
		mintime = eventtime;
	}
    }
    nextevent = now + mintime;
#ifndef JIT
    cycle_state->end = nextevent - 1;
    if (!cycle_state->frozen)
	cycle_state->budget = (long) (mintime - 1) << cycle_state->shift;
#endif
}

#ifndef JIT
static uae_u32 free_time;	/* for adapt_cpu_clock () */
/*
 * An event is due within the next cycles, or it is time to look at the clock.
 */
void do_cycles_slow (void)
{
    struct cycle_state *cs = cycle_state;
    unsigned long target = get_cycles ();	/* the CPU has got this far */

    /* With the CPU at the highest speed the last line of a frame lasts until
     * the real time has caught up. Meanwhile no cycles pass. */
    if (is_lastline && (cs->frozen || (long) (target - eventtab[ev_hsync].evtime) >= 0)) {
	frame_time_t rpt = uae_gethrtime ();
	frame_time_t v   = rpt - vsyncmintime;
	if (v > syncbase || v < -(syncbase))
	    vsyncmintime = rpt;
	if (v < 0) {
	    if (cs->frozen)
		perf.free_batches++;
	    else {
		frozen_since  = rpt;
		cs->frozen    = 1;
		cs->frozen_at = nextevent - 1;
	    }
	    cs->budget = BUDGET_FROZEN;
	    if (eventtab[ev_blitter].active)
		blitter_poll ();
	    return;
	}
    }
    if (cs->frozen) {
	perf.free_batches++;
	{
	    uae_u32 t = (uae_u32) uae_gethrtime () - (uae_u32) frozen_since;

	    perf.free_time += t;
	    free_time      += t;
	}
	cs->frozen = 0;
    }

    {
    int part = perf_enter (PP_EVENTS);
    while ((long) (target - nextevent) >= 0) {
	unsigned long now = nextevent;
	int i;

	cs->end    = now;	/* this is what get_cycles () tells now */
	cs->budget = 0;

	for (i = 0; i < ev_max; i++) {
	    if (eventtab[i].active && eventtab[i].evtime == now)
		(*eventtab[i].handler) ();
	}
	events_schedule ();
    }
    perf_leave (part);
    }
    cs->end    = nextevent - 1;
    cs->budget = (long) (cs->end - target) << cs->shift;
}

/*
 * "Fastest possible": what is left of the real time of a frame belongs to the CPU, and it
 * gets that in the last line, where the time of the chipset stands still. But many programs
 * work in turns with the blitter and the beam, and need a fast CPU all over the frame. At
 * 7 MHz some took two frames for what an A1200 does in one. So never be slower there than
 * the real CPU, and faster as long as enough time is left. Called once per frame.
 */
#define ADAPT_FRAMES 10

int max_cpu_shift;

void adapt_cpu_clock (void)
{
    static int frames, wait;
    int shift = cycle_state->shift;
    uae_u32 all;

    if (max_cpu_shift == 0)
	return;			/* 68000: programs which rely on its speed */
    if (shift < max_cpu_shift) {
	set_cpu_clock (max_cpu_shift);
	return;
    }
    if (wait > 0)
	wait--;
    if (++frames < ADAPT_FRAMES)
	return;
    all = (uae_u32) vsynctime * ADAPT_FRAMES;
    if (free_time < all / 6 && shift > max_cpu_shift) {
	set_cpu_clock (shift - 1);
	wait = 500;		/* it will not be better soon */
    } else if (free_time > all / 2 && shift < max_cpu_shift + 2 && !wait)
	set_cpu_clock (shift + 1);
    frames    = 0;
    free_time = 0;
}

/* How much faster than the 68000 of an A500 is the CPU? Twice for each step. */
void set_cpu_clock (int shift)
{
    struct cycle_state *cs = cycle_state;

    if (cs->shift != shift) {
	if (!cs->frozen)
	    cs->budget = shift > cs->shift ? cs->budget << (shift - cs->shift) : cs->budget >> (cs->shift - shift);
	cs->shift = shift;
    }
}
#endif

/*
 * Handle all events due at current time
 */
void handle_active_events (void)
{
    int i;
    for (i = 0; i < ev_max; i++) {
	if (eventtab[i].active && eventtab[i].evtime == get_cycles ()) {
	    (*eventtab[i].handler)();
	}
    }
}
