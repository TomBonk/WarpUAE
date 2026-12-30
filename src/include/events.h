/* Modified for WarpUAE, 2026-12-29 to 2026-12-30. See the git log or CHANGES-WarpUAE. */
#ifndef EVENTS_H
#define EVENTS_H

 /*
  * UAE - The Un*x Amiga Emulator
  *
  * Events
  * These are best for low-frequency events. Having too many of them,
  * or using them for events that occur too frequently, can cause massive
  * slowdown.
  *
  * Copyright 1995-1998 Bernd Schmidt
  */

#undef EVENT_DEBUG

#include "machdep/rpt.h"
#include "hrtimer.h"

/* Every Amiga hardware clock cycle takes this many "virtual" cycles.  This
 * used to be hardcoded as 1, but using higher values allows us to time some
 * stuff more precisely.
 * 512 is the official value from now on - it can't change, unless we want
 * _another_ config option "finegrain2_m68k_speed".
 *
 * We define this value here rather than in events.h so that gencpu.c sees
 * it.
 */
#define CYCLE_UNIT 512

/* This one is used by cfgfile.c.  We could reduce the CYCLE_UNIT back to 1,
 * I'm not 100% sure this code is bug free yet.
 */
#define OFFICIAL_CYCLE_UNIT 512

extern volatile frame_time_t vsynctime, vsyncmintime;
extern void reset_frame_rate_hack (void);
extern int rpt_available;
extern frame_time_t syncbase;

extern void compute_vsynctime (void);
extern void do_cycles_ce (long cycles);


#ifdef JIT
extern unsigned long currcycle;
#else
/*
 * The time is kept as the number of cycles which are left until the next event:
 * the interpreter then has only one number to look at (see cpu_fast.h).
 * This is the first member of regs.
 */
struct cycle_state {
    long          budget;	/* cycles left until ... */
    unsigned long end;		/* ... this time, the last cycle before the next
				 * event. If the budget is negative it is due. */
    unsigned long frozen_at;	/* if frozen: the current time */
    int           frozen;	/* waiting for the real time, budget only counts
				 * the cycles until the clock is looked at again */
    int           shift;	/* the budget is in units of the CPU, which are
				 * 1 << shift times shorter for a faster one */
};
extern struct cycle_state *const cycle_state;

# define BUDGET_FROZEN (3000 * CYCLE_UNIT)

/* Where the time goes, in ticks of uae_gethrtime(). Logged and cleared by the
 * graphics driver. */
struct perf {
    uae_u32 free_time;		/* left over for the CPU at the highest speed */
    uae_u32 free_batches;	/* how many times BUDGET_FROZEN it ran then */
    uae_u32 vsync_time;		/* in vsync_handler() ... */
    uae_u32 display_time;	/* ... and thereof: OS calls to show the picture */
    uae_u32 loops;		/* returns of the opcodes to the loop */
    uae_u32 blits;
    uae_u32 custom;		/* accesses of the CPU to the custom chips */
};
extern struct perf perf;

/* Where the time goes: each moment belongs to the innermost part which is running */
enum perf_part { PP_CPU, PP_EVENTS, PP_HSYNC, PP_COPPER, PP_SPRITES, PP_LINE, PP_AUDIO, PP_CIA, PP_BLITTER,
		 PP_CUSTOM, PP_VSYNC, PP_DRAW, PP_DISPLAY, PP_INPUT, PP_MAX };
extern uae_u32 perf_part_time[PP_MAX];
extern int perf_enter (int part);	/* gives the one before, for perf_leave () */
extern void perf_leave (int part);
#define PERF_PART(part, what) do { int part_ = perf_enter (part); what; perf_leave (part_); } while (0)

extern void do_cycles_slow (void);
extern void set_cpu_clock (int shift);
extern void adapt_cpu_clock (void);
extern int  max_cpu_shift;	/* the lowest one with the CPU at the highest speed */
#endif
extern unsigned int is_lastline;

extern unsigned long nextevent;

typedef void (*evfunc)(void);

struct ev
{
    int active;
    unsigned long int evtime, oldcycles;
    evfunc handler;
};

enum {
    ev_hsync, ev_copper, ev_audio, ev_cia, ev_blitter, ev_disk,
    ev_max
};

extern struct ev eventtab[ev_max];

extern void init_eventtab (void);
extern void events_schedule (void);
extern void handle_active_events (void);

#ifdef JIT
/* For faster cycles handling */
extern signed long pissoff;
#endif

/*
 * Handle all events pending within the next cycles_to_add cycles
 */
STATIC_INLINE void do_cycles (unsigned int cycles_to_add)
{
#ifndef JIT
    cycle_state->budget -= (long) cycles_to_add << cycle_state->shift;
    if (cycle_state->budget < 0)
	do_cycles_slow ();
#else
    if ((pissoff -= cycles_to_add) >= 0)
	return;

    cycles_to_add = -pissoff;
    pissoff = 0;

    if (is_lastline && eventtab[ev_hsync].evtime - currcycle <= cycles_to_add) {
	frame_time_t rpt = uae_gethrtime ();
	frame_time_t v   = rpt - vsyncmintime;
	if (v > syncbase || v < -(syncbase))
	    vsyncmintime = rpt;
	if (v < 0) {
#ifdef JIT
	    pissoff = 3000 * CYCLE_UNIT;
#endif
	    return;
	}
    }

    while ((nextevent - currcycle) <= cycles_to_add) {
	int i;
	cycles_to_add -= (nextevent - currcycle);
	currcycle = nextevent;

	for (i = 0; i < ev_max; i++) {
	     if (eventtab[i].active && eventtab[i].evtime == currcycle)
		  (*eventtab[i].handler)();
	}
	events_schedule ();
    }

    currcycle += cycles_to_add;
#endif /* JIT */
}

/* The same for the time which the CPU has used */
STATIC_INLINE void do_cpu_cycles (unsigned int cycles)
{
#ifdef JIT
    do_cycles (cycles);
#else
    cycle_state->budget -= cycles;
    if (cycle_state->budget < 0)
	do_cycles_slow ();
#endif
}

STATIC_INLINE unsigned long get_cycles (void)
{
#ifdef JIT
    return currcycle;
#else
    return cycle_state->frozen ? cycle_state->frozen_at : cycle_state->end - (cycle_state->budget >> cycle_state->shift);
#endif
}

STATIC_INLINE void set_cycles (unsigned long x)
{
#ifdef JIT
    currcycle = x;
#endif
}

STATIC_INLINE void cycles_do_special (void)
{
#ifdef JIT
    if (pissoff >= 0)
	pissoff = -1;
#endif
}

STATIC_INLINE void do_extra_cycles (unsigned long cycles_to_add)
{
#ifdef JIT
    pissoff -= cycles_to_add;
#endif
}
#endif
