/* Modified for WarpUAE, 2026-12-29. See the git log or CHANGES-WarpUAE. */
/*
 * E-UAE - The portable Amiga emulator
 *
 * Copyright 2004-2006 Richard Drummond
 *
 * Start-up and support functions for Amiga target
 */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "uae.h"
#include "xwin.h"
#include "debug.h"

#include "signal.h"

#include "version.h"

#define  __USE_BASETYPE__
#include <proto/exec.h>
#undef   __USE_BASETYPE__
#include <exec/execbase.h>
#include <proto/timer.h>

#ifdef __WARPOS__
# include <powerpc/powerpc.h>
# include <powerpc/powerpc_protos.h>
#endif

#ifdef USE_SDL
# include <SDL.h>
#endif

#define WARPOS_STACK_SIZE (256 * 1024)

/* Get compiler/libc to enlarge stack to this size - if possible */
#if defined __PPC__ || defined __ppc__ || defined POWERPC || defined __POWERPC__
# define MIN_STACK_SIZE  (64 * 1024)
#else
# define MIN_STACK_SIZE  (32 * 1024)
#endif

#if defined __libnix__ || defined __ixemul__
/* libnix requires that we link against the swapstack.o module */
unsigned int __stack = MIN_STACK_SIZE;
#else
# if !defined __MORPHOS__ && !defined __AROS__
/* clib2 minimum stack size. Use this on OS3.x and OS4.0. */
unsigned int __stack_size = MIN_STACK_SIZE;
# endif
#endif

#ifdef __WARPOS__
struct Library *TimerBase;
#else
struct Device *TimerBase;
#endif
#ifdef __amigaos4__
struct Library *ExpansionBase;
struct TimerIFace *ITimer;
struct ExpansionIFace *IExpansion;
#endif

//Version tag string for AmigaOS version command
//Not perfect: format of date supposed to be: dd.MM.yyyy, but that format is not available
//at compile time. Could be resolved using a clever define in the makefile...
char* AMIGAOS_VERSION_TAG = "$VER: " UAE_VERSION_STRING " (" __DATE__ ")";

static void free_libs (void)
{
#ifdef __amigaos4__
    if (ITimer)
	DropInterface ((struct Interface *)ITimer);
    if (IExpansion)
	DropInterface ((struct Interface *)IExpansion);
    if (ExpansionBase)
	CloseLibrary (ExpansionBase);
#endif
}

static void init_libs (void)
{
    atexit (free_libs);

    TimerBase = (void *) FindName(&SysBase->DeviceList, "timer.device");

#ifdef __amigaos4__
    ITimer = (struct TimerIFace *) GetInterface((struct Library *)TimerBase, "main", 1, 0);

    ExpansionBase = OpenLibrary ("expansion.library", 0);
    if (ExpansionBase)
	IExpansion = (struct ExpansionIFace *) GetInterface(ExpansionBase, "main", 1, 0);

    if(!ITimer || !IExpansion)
	exit (20);
#endif
}

#ifdef __WARPOS__
# include <proto/dos.h>
extern void guiport_init (void); /* guiport.c */
#endif

#ifdef __WARPOS__
/*
 * Every OS call of the PPC is run by our 68k task. At priority 0 it has to
 * wait for its turn whenever another task is busy, for up to a time slice of
 * exec, and the emulation and its sound with it. The calls are short, so this
 * does not take much away from the others.
 *
 * Only while somebody plays: with another window active, or paused, the task
 * goes back to where it was, see task_priority().
 */
#define TASK_PRIORITY 5

static BYTE old_priority;
static int  raised;

void task_priority (int raise)
{
    raise = raise && old_priority < TASK_PRIORITY;	/* else the user knows better */
    if (raise != raised) {
	raised = raise;
	SetTaskPri (FindTask (NULL), raise ? TASK_PRIORITY : old_priority);
    }
}

static void restore_priority (void)
{
    task_priority (0);
}

static void raise_priority (void)
{
    old_priority = FindTask (NULL)->tc_Node.ln_Pri;
    task_priority (1);
    atexit (restore_priority);
    write_log ("Task priority was %d, now %d\n", old_priority, raised ? TASK_PRIORITY : old_priority);
}
#endif

#ifdef __WARPOS__
extern int start_program (const char *name, const char *args); /* guiport.c */
extern int syscheck_running;

/* Runs behind all other exit functions */
static void close_log (void)
{
    write_log ("exit: done\n");
    set_logfile (0);
}
#endif

static int fromWB;
static FILE *logfile;

/*
 * Amiga-specific main entry
 */
int main (int argc, char *argv[])
{
#ifdef __WARPOS__
    /* Must come first: ChangeStack() moves the live frames, but does not
     * relocate pointers to objects on the stack. */
    if (ChangeStack (WARPOS_STACK_SIZE) == CHSTACK_NOMEM)
	return 20;
#endif

    fromWB = argc == 0;
#ifdef __WARPOS__
    /* stderr cannot be redirected with > in the shell */
    set_logfile ("PROGDIR:uae.log");
    atexit (close_log);
    {
	const struct Task *me = FindTask (NULL);
	const ULONG stack = (ULONG) me->tc_SPUpper - (ULONG) me->tc_SPLower;

	write_log ("68k stack: %lu bytes%s\n", (unsigned long) stack, stack < 32768 ? ". TOO SMALL, use: stack 65536" : "");
    }
    /* If it is in our drawer, it watches the system until we are gone */
    if (start_program ("PROGDIR:syscheck", " PROGDIR:ppm.txt watch")) {
	syscheck_running = 1;
	Delay (50);
    }
#else

    if (fromWB)
	set_logfile ("T:E-UAE.log");
#endif

    init_libs ();

#ifdef __WARPOS__
    raise_priority ();
    guiport_init ();
#endif

#ifdef USE_SDL
    init_sdl ();
#endif

    real_main (argc, argv);

#ifndef __WARPOS__
    if (fromWB)
	set_logfile (0);
#endif

    return 0;
}

/*
 * Handle CTRL-C signals
 */
static RETSIGTYPE sigbrkhandler(int foo)
{
#ifdef DEBUGGER
    activate_debugger ();
#endif
}

void setup_brkhandler (void)
{
#ifdef HAVE_SIGACTION
    struct sigaction sa;
    sa.sa_handler = (void*)sigbrkhandler;
    sa.sa_flags = 0;
    sa.sa_flags = SA_RESTART;
    sigemptyset (&sa.sa_mask);
    sigaction (SIGINT, &sa, NULL);
#else
    signal (SIGINT,sigbrkhandler);
#endif
}


/*
 * Handle target-specific cfgfile options
 */
void target_save_options (FILE *f, const struct uae_prefs *p)
{
}

int target_parse_option (struct uae_prefs *p, const char *option, const char *value)
{
    return 0;
}

void target_default_options (struct uae_prefs *p)
{
}
