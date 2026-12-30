/* syscheck: what is wrong with the right mouse button and the system?
 * Usage: syscheck file [watch]. Press the right button a few times while it waits (15 seconds).
 * watch: until the emulator has been gone for 15 seconds. The emulator starts it like this if it
 * is in its drawer. Each line is on the disk at once.
 * m68k-amigaos-gcc -noixemul -m68020 -O2 -o syscheck syscheck.c */
#include <exec/memory.h>
#include <exec/execbase.h>
#include <exec/interrupts.h>
#include <hardware/intbits.h>
#include <devices/input.h>
#include <devices/inputevent.h>
#include <dos/dosextens.h>
#include <intuition/intuitionbase.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Device *InputBase;
#define RING 256
static struct { UWORD code, qual; UBYTE stage; } ring[RING];
static volatile ULONG ring_in;
static volatile ULONG all;
static ULONG ring_out;

static void note_buttons (struct InputEvent *e, int stage)
{
    for (; e; e = e->ie_NextEvent) {
	all += !stage;
	if (e->ie_Class == IECLASS_RAWMOUSE && e->ie_Code != IECODE_NOBUTTON) {
	    ULONG n = ring_in % RING;

	    ring[n].code  = e->ie_Code;
	    ring[n].qual  = e->ie_Qualifier;
	    ring[n].stage = stage;
	    ring_in++;
	}
    }
}

/* In front of all others, and right in front of Intuition (50): does everything get that far? */
static struct InputEvent *watch (struct InputEvent *list __asm ("a0"), APTR data __asm ("a1"))
{
    note_buttons (list, 0);
    return list;
}

static struct InputEvent *watch_late (struct InputEvent *list __asm ("a0"), APTR data __asm ("a1"))
{
    note_buttons (list, 1);
    return list;
}

static ULONG peek_qualifier (void)
{
    register ULONG d0 __asm ("d0");
    register void *a6 __asm ("a6") = InputBase;

    __asm volatile ("jsr a6@(-42:W)" : "=r" (d0) : "r" (a6) : "d1", "a0", "a1", "cc", "memory");
    return d0 & 0xffff;
}

static ULONG free_pot_bits (void)
{
    APTR base = OpenResource ("potgo.resource");
    register ULONG d0 __asm ("d0") = 0xff01;
    register void *a6 __asm ("a6") = base;
    ULONG got;

    __asm volatile ("jsr a6@(-6:W)" : "+r" (d0) : "r" (a6) : "d1", "a0", "a1", "cc", "memory");
    got = d0 & 0xffff;
    d0  = got;
    __asm volatile ("jsr a6@(-12:W)" : "+r" (d0) : "r" (a6) : "d1", "a0", "a1", "cc", "memory");
    return got;
}

/* Collected under Forbid (), printed later */
static struct { char name[40]; ULONG lower, upper, free, sum, chunks, bad, after; } mem[16];
static int mems;

static void check_memory (void)
{
    struct MemHeader *h;

    Forbid ();
    for (h = (struct MemHeader *) SysBase->MemList.lh_Head; h->mh_Node.ln_Succ && mems < 16; h = (struct MemHeader *) h->mh_Node.ln_Succ) {
	struct MemChunk *c;
	ULONG last = (ULONG) h->mh_Lower;

	strncpy (mem[mems].name, h->mh_Node.ln_Name ? h->mh_Node.ln_Name : "?", 39);
	mem[mems].lower = (ULONG) h->mh_Lower;
	mem[mems].upper = (ULONG) h->mh_Upper;
	mem[mems].free  = h->mh_Free;
	for (c = h->mh_First; c; c = c->mc_Next) {
	    ULONG a = (ULONG) c;

	    if ((a & 7) || a < last || a + c->mc_Bytes > (ULONG) h->mh_Upper || (c->mc_Bytes & 7) || !c->mc_Bytes) {
		mem[mems].bad   = a;
		mem[mems].after = last;
		break;
	    }
	    last = a + c->mc_Bytes;
	    mem[mems].sum += c->mc_Bytes;
	    mem[mems].chunks++;
	}
	mems++;
    }
    Permit ();
}

static struct { char name[40]; int pri, state; ULONG wait; char kind; LONG window; } task[100];
static int tasks;

static void add_tasks (struct List *l, char kind)
{
    struct Task *t;

    for (t = (struct Task *) l->lh_Head; t->tc_Node.ln_Succ && tasks < 100; t = (struct Task *) t->tc_Node.ln_Succ) {
	const char *n = t->tc_Node.ln_Name;

	if (t->tc_Node.ln_Type == NT_PROCESS) {
	    struct CommandLineInterface *cli = BADDR (((struct Process *) t)->pr_CLI);

	    task[tasks].window = (LONG) ((struct Process *) t)->pr_WindowPtr;
	    if (cli && cli->cli_CommandName) {
		UBYTE *b = BADDR (cli->cli_CommandName);
		int len = b[0] > 39 ? 39 : b[0];

		if (len) {
		    memcpy (task[tasks].name, b + 1, len);
		    n = 0;
		}
	    }
	}
	if (n)
	    strncpy (task[tasks].name, n, 39);
	task[tasks].pri  = t->tc_Node.ln_Pri;
	task[tasks].wait = t->tc_SigWait;
	task[tasks].kind = kind;
	tasks++;
    }
}

static FILE *f;
static struct DateStamp t0;

static void stamp (void)
{
    struct DateStamp t;
    LONG ticks;

    DateStamp (&t);
    ticks = ((t.ds_Days - t0.ds_Days) * 1440 + t.ds_Minute - t0.ds_Minute) * 3000 + t.ds_Tick - t0.ds_Tick;
    fprintf (f, "%4ld.%02ld ", ticks / 50, ticks % 50 * 2);
}

/* Not only into our buffer: the file may be copied while we are running */
static void to_disk (const char *name)
{
    fclose (f);
    f = fopen (name, "a");
}

static void describe_window (char *d, struct Window *w)
{
    struct Task *t = w->UserPort ? w->UserPort->mp_SigTask : 0;

    sprintf (d, "%.30s, task %.30s, flags %08lx idcmp %08lx menu %08lx%s%s%s%s", w->Title ? (char *) w->Title : "(no title)",
	     t && t->tc_Node.ln_Name ? t->tc_Node.ln_Name : "?", w->Flags, w->IDCMPFlags, (ULONG) w->MenuStrip,
	     w == IntuitionBase->ActiveWindow ? " ACTIVE" : "", w->Flags & WFLG_RMBTRAP ? " RMBTRAP" : "",
	     w->IDCMPFlags & IDCMP_MENUVERIFY ? " MENUVERIFY" : "", w->Flags & WFLG_MENUSTATE ? " MENUSTATE" : "");
}

static void show_ports (void)
{
    fprintf (f, "qualifier %04lx, free pot bits %04lx, POTGOR %04x, JOY0DAT %04x, JOY1DAT %04x, CIAA PRA %02x DDRA %02x\n", peek_qualifier (),
	     free_pot_bits (), *(volatile UWORD *) 0xdff016, *(volatile UWORD *) 0xdff00a, *(volatile UWORD *) 0xdff00c,
	     *(volatile UBYTE *) 0xbfe001, *(volatile UBYTE *) 0xbfe201);
}

static void show_system (void)
{
    static char win[60][200];
    ULONG lock, i, wins = 0;

    show_ports ();
    lock = LockIBase (0);
    {
	struct Screen *s;

	for (s = IntuitionBase->FirstScreen; s && wins < 50; s = s->NextScreen) {
	    struct Window *w;

	    sprintf (win[wins++], "screen %08lx: %.50s%s", (ULONG) s, s->Title ? (char *) s->Title : "?", s == IntuitionBase->ActiveScreen ? " ACTIVE" : "");
	    for (w = s->FirstWindow; w && wins < 58; w = w->NextWindow) {
		strcpy (win[wins], "  ");
		describe_window (win[wins++] + 2, w);
	    }
	}
	if (!IntuitionBase->ActiveWindow)
	    strcpy (win[wins++], "no active window");
    }
    UnlockIBase (lock);
    for (i = 0; i < wins; i++)
	fprintf (f, "%s\n", win[i]);

    mems = 0;
    memset (mem, 0, sizeof mem);
    check_memory ();
    for (i = 0; i < mems; i++)
	fprintf (f, "memory %-20s %08lx-%08lx free %lu in %lu chunks: %s %08lx (behind %08lx)\n", mem[i].name, mem[i].lower, mem[i].upper,
		 mem[i].free, mem[i].chunks, mem[i].bad ? "DAMAGED at" : mem[i].sum != mem[i].free ? "WRONG SUM" : "ok", mem[i].bad, mem[i].after);

    tasks = 0;
    memset (task, 0, sizeof task);
    Disable ();
    add_tasks (&SysBase->TaskReady, 'R');
    add_tasks (&SysBase->TaskWait, 'W');
    Enable ();
    for (i = 0; i < tasks; i++)
	fprintf (f, "%c %4d wait %08lx window %08lx %s\n", task[i].kind, task[i].pri, task[i].wait, task[i].window, task[i].name);
}

/* Our handler is in the list of input.device, and so are the others */
static void show_handlers (struct Interrupt *own)
{
    static struct { char name[40]; int pri; } h[40];
    struct Node *n;
    int i, count = 0;

    Forbid ();
    for (n = &own->is_Node; n->ln_Pred && n->ln_Pred->ln_Pred; n = n->ln_Pred)
	;
    for (; n->ln_Succ && count < 40; n = n->ln_Succ, count++) {
	strncpy (h[count].name, n->ln_Name ? n->ln_Name : "(no name)", 39);
	h[count].pri = n->ln_Pri;
    }
    Permit ();
    for (i = 0; i < count; i++)
	fprintf (f, "input handler %4d %s\n", h[i].pri, h[i].name);
}

/* The order matters: wheel mouse drivers use the lines of the buttons for a moment */
static void show_vblank (void)
{
    static struct { char name[40]; int pri; } h[40];
    static ULONG shown;
    struct Node *n;
    ULONG sum = 0;
    int i, count = 0;

    Disable ();
    for (n = ((struct List *) SysBase->IntVects[INTB_VERTB].iv_Data)->lh_Head; n->ln_Succ && count < 40; n = n->ln_Succ, count++) {
	strncpy (h[count].name, n->ln_Name ? n->ln_Name : "(no name)", 39);
	h[count].pri = n->ln_Pri;
	sum = sum * 31 + (ULONG) n;
    }
    Enable ();
    if (sum == shown)
	return;
    shown = sum;
    for (i = 0; i < count; i++) {
	stamp ();
	fprintf (f, "vertical blank server %4d %s\n", h[i].pri, h[i].name);
    }
}

/* Anybody who does not get the CPU, any damage in the free memory? */
static void show_health (void)
{
    int i;

    mems = 0;
    memset (mem, 0, sizeof mem);
    check_memory ();
    for (i = 0; i < mems; i++)
	if (mem[i].bad || mem[i].sum != mem[i].free) {
	    stamp ();
	    fprintf (f, "MEMORY LIST DAMAGED: %s at %08lx behind %08lx, sum %lu free %lu\n", mem[i].name, mem[i].bad, mem[i].after, mem[i].sum, mem[i].free);
	}
    tasks = 0;
    memset (task, 0, sizeof task);
    Disable ();
    add_tasks (&SysBase->TaskReady, 'R');
    Enable ();
    for (i = 0; i < tasks; i++) {
	stamp ();
	fprintf (f, "ready, but not running: %d %s\n", task[i].pri, task[i].name);
    }
}

int main (int argc, char **argv)
{
    static struct Interrupt handler, late;
    static char now[220], before[220];
    struct MsgPort *port = CreateMsgPort ();
    struct IOStdReq *io = (struct IOStdReq *) CreateIORequest (port, sizeof *io);
    struct Library *ll;
    UWORD pot = 0, last = 0xffff;
    int watching = argc > 2, seen = 0, left = 15 * 50, ticks = 0, phase = 0;

    if (argc < 2 || !io || OpenDevice ("input.device", 0, (struct IORequest *) io, 0)) {
	printf ("usage: syscheck file [watch]\n");
	return 10;
    }
    InputBase = io->io_Device;
    if (!(f = fopen (argv[1], "w")))
	return 10;
    DateStamp (&t0);
    show_system ();
    if ((ll = OpenLibrary ("lowlevel.library", 0))) {
	fprintf (f, "lowlevel.library %d.%d, %d bytes of functions\n", ll->lib_Version, ll->lib_Revision, ll->lib_NegSize);
	CloseLibrary (ll);
    }
    handler.is_Node.ln_Type = late.is_Node.ln_Type = NT_INTERRUPT;
    handler.is_Node.ln_Name = late.is_Node.ln_Name = "syscheck";
    handler.is_Node.ln_Pri  = 100;
    late.is_Node.ln_Pri     = 51;
    handler.is_Code         = (void *) watch;
    late.is_Code            = (void *) watch_late;
    io->io_Command = IND_ADDHANDLER;
    io->io_Data    = &handler;
    DoIO ((struct IORequest *) io);
    io->io_Data    = &late;
    DoIO ((struct IORequest *) io);
    show_handlers (&handler);
    show_vblank ();
    if (watching)
	SetTaskPri (FindTask (0), 10);
    to_disk (argv[1]);
    if (!watching)
	printf ("Press the RIGHT mouse button three times now, over an empty part of the Workbench.\n");

    while (left > 0 && f) {
	int wrote = 0;

	pot = *(volatile UWORD *) 0xdff016 & 0x0500;
	if (pot != last) {
	    stamp ();
	    fprintf (f, "line of the right button %s, of the middle one %s\n", pot & 0x400 ? "up" : "DOWN", pot & 0x100 ? "up" : "DOWN");
	    last  = pot;
	    wrote = 1;
	}
	while (ring_out != ring_in) {
	    ULONG n = ring_out++ % RING;

	    stamp ();
	    fprintf (f, "event %s %s, qualifier %04x%s\n", (ring[n].code & 0x7f) == IECODE_LBUTTON ? "left" : (ring[n].code & 0x7f) == IECODE_RBUTTON
		     ? "RIGHT" : "other", ring[n].code & IECODE_UP_PREFIX ? "up" : "down", ring[n].qual, ring[n].stage ? ", in front of Intuition" : "");
	    wrote = 1;
	}
	{
	    ULONG lock = LockIBase (0);

	    strcpy (now, "active window: ");
	    if (IntuitionBase->ActiveWindow)
		describe_window (now + 15, IntuitionBase->ActiveWindow);
	    else
		strcat (now, "none");
	    UnlockIBase (lock);
	}
	if (strcmp (now, before)) {
	    stamp ();
	    fprintf (f, "%s\n", now);
	    strcpy (before, now);
	    wrote = 1;
	}
	if (++ticks % 500 == 0) {
	    stamp ();
	    fprintf (f, "%lu input events, ", all);
	    show_ports ();
	    show_health ();
	    wrote = 1;
	}
	if (ticks % 50 == 0)
	    show_vblank ();
	if (wrote)
	    to_disk (argv[1]);
	if (watching) {
	    struct MsgPort *p;

	    Forbid ();
	    p = FindPort ("E-UAE");
	    Permit ();
	    if (p) {
		if (!seen) {
		    stamp ();
		    fprintf (f, "--- the emulator is there\n");
		}
		if (seen != 1 || p->mp_Node.ln_Pri != phase) {
		    phase = p->mp_Node.ln_Pri;
		    stamp ();
		    fprintf (f, "--- %s\n", phase == 0 ? "starting" : phase == 1 ? "its window is open"
			     : "it reads the joystick port from now on");
		    show_ports ();
		    to_disk (argv[1]);
		}
		seen = 1;
		left = 15 * 50;
	    } else if (seen == 1) {
		seen = 2;
		stamp ();
		fprintf (f, "--- the emulator is gone\n");
	    }
	}
	if (!watching || seen != 1)
	    left--;
	Delay (1);
    }
    io->io_Command = IND_REMHANDLER;
    io->io_Data    = &handler;
    DoIO ((struct IORequest *) io);
    io->io_Data    = &late;
    DoIO ((struct IORequest *) io);
    if (f) {
	fprintf (f, "--- end\n");
	show_system ();
	fclose (f);
    }
    CloseDevice ((struct IORequest *) io);
    DeleteIORequest ((struct IORequest *) io);
    DeleteMsgPort (port);
    if (!watching)
	printf ("Done: %s\n", argv[1]);
    return 0;
}
