/*
 * E-UAE - The portable Amiga emulator
 *
 * Message port through which the external GUI controls the emulator
 */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "uae.h"
#include "gui.h"
#include "inputdevice.h"
#include "xwin.h"
#ifdef FILESYS
# include "filesys.h"
#endif
#ifdef SAVESTATE
# include "savestate.h"
#endif
#ifdef ACTION_REPLAY
# include "ar.h"
#endif

#include <exec/ports.h>
#include <exec/memory.h>
#include <proto/exec.h>
#ifdef __WARPOS__
# include <dos/dos.h>
# include <dos/dostags.h>
# include <proto/dos.h>
#endif

#include "guiport.h"

extern void gfx_show_screen (void);

static struct MsgPort      *port;
static struct UaeGuiStatus *status;

static void tell_gui (ULONG request)
{
    if (status) {
	status->us_Request = request;
	Signal ((struct Task *) status->us_Task, status->us_SigMask);
    }
}

/* A 68k program from our drawer, args with a blank in front or empty */
int start_program (const char *name, const char *args)
{
#ifdef __WARPOS__
    char cmd[320];
    struct TagItem tags[7];
    BPTR lock, in, out;
    int ok;

    if (!(lock = Lock ((STRPTR) name, SHARED_LOCK)))
	return 0;
    cmd[0] = '"';
    ok = NameFromLock (lock, (STRPTR) cmd + 1, 280);
    UnLock (lock);
    if (!ok)
	return 0;
    strcat (cmd, "\"");
    strcat (cmd, args);

    in  = Open ((STRPTR) "NIL:", MODE_OLDFILE);
    out = Open ((STRPTR) "NIL:", MODE_NEWFILE);
    tags[0].ti_Tag = SYS_Input;    tags[0].ti_Data = (ULONG) in;
    tags[1].ti_Tag = SYS_Output;   tags[1].ti_Data = (ULONG) out;
    tags[2].ti_Tag = SYS_Asynch;   tags[2].ti_Data = TRUE;
    tags[3].ti_Tag = NP_StackSize; tags[3].ti_Data = 32768;
    tags[4].ti_Tag = NP_Priority;  tags[4].ti_Data = 0;	/* not ours */
    tags[5].ti_Tag = NP_WindowPtr; tags[5].ti_Data = 0;	/* ours may be closed before */
    tags[6].ti_Tag = TAG_DONE;     tags[6].ti_Data = 0;
    if (SystemTagList ((STRPTR) cmd, tags) != -1)
	return 1;
    Close (in);
    Close (out);
#endif
    return 0;
}

/* For syscheck: what are we doing? 1: window open, 2: reading the joystick port */
int syscheck_running;

void guiport_phase (int phase)
{
    if (syscheck_running && port)
	port->mp_Node.ln_Pri = phase;
}

/* No GUI: start it, it finds our port by itself */
static int start_gui (void)
{
    return port && start_program ("PROGDIR:uaegui", "");
}

/* Hotkey: stop the emulation and open the GUI. Again: go on. */
void guiport_pause (void)
{
    if (uae_get_state () == UAE_STATE_PAUSED) {
	uae_resume ();
	tell_gui (UGR_HIDE);
	gfx_show_screen ();
	return;
    }
    if (status)
	tell_gui (UGR_SHOW);
    else if (!start_gui ()) {
	write_log ("GUI is not running and cannot be started.\n");
	return;
    }
    uae_pause ();
}

/* Called for the GUI hotkeys: -1 is the GUI itself, 0-3 are the drives */
void guiport_display (int shortcut)
{
    flush_log ();
    if (!status) {
	if (shortcut != -1 || !start_gui ())
	    write_log ("GUI is not running.\n");
    }
    else if (shortcut >= 0 && shortcut <= 3)
	tell_gui (UGR_FLOPPY + shortcut);
    else if (shortcut == -1)
	tell_gui (UGR_SHOW);
}

static void do_command (struct UaeGuiMsg *msg)
{
    static char line[UAEGUI_MAXCMD];

    if (!msg->gm_Command)
	return;
    strncpy (line, msg->gm_Command, sizeof line - 1);
    if (line[0] == '!')
	write_log ("GUI: %s\n", line);

    if (line[0] != '!') {
	cfgfile_parse_line (&changed_prefs, line, 0);
	if (!strncmp (line, "joyport", 7) || !strncmp (line, "input.", 6))
	    inputdevice_config_change ();
    }
    else if (!strcmp (line, "!screenshot"))
	screenshot (1);
    else if (!strcmp (line, "!attach"))
	status = msg->gm_Status;
    else if (!strcmp (line, "!detach")) {
	status = 0;
	uae_resume ();	/* nobody else would do it */
	gfx_show_screen ();
    } else if (!strcmp (line, "!resume")) {
	uae_resume ();
	gfx_show_screen ();
    } else if (!strcmp (line, "!reset"))
	uae_reset (0);
    else if (!strcmp (line, "!hardreset"))
	uae_reset (1);
#ifdef FILESYS
    else if (!strcmp (line, "!hdclear"))
	free_mountinfo (currprefs.mountinfo);
#endif
#ifdef SAVESTATE
    else if (!strncmp (line, "!save ", 6)) {
	FILE *f;

	remove (line + 6);
	savestate_initsave (line + 6, 1);
	save_state (line + 6, "");
	if ((f = fopen (line + 6, "rb")))
	    fclose (f);
	else
	    msg->gm_Status = 0;
    } else if (!strncmp (line, "!load ", 6)) {
	savestate_initsave (line + 6, 1);
	savestate_state = STATE_DORESTORE;	/* at the next vsync */
    }
#endif
#ifdef ACTION_REPLAY
    else if (!strcmp (line, "!freeze")) {
	if (!action_replay_freeze ())
	    msg->gm_Status = 0;
    }
#endif
    else if (!strcmp (line, "!quit"))
	uae_quit ();
}

void guiport_poll (void)
{
    struct UaeGuiMsg *msg;

    if (!port)
	return;
#ifdef __WARPOS__
    /* Peek first: an empty GetMsg() costs a 68k context switch per frame */
    if (!((volatile struct Node *) ((volatile struct List *) &port->mp_MsgList)->lh_Head)->ln_Succ)
	return;
#endif
    while ((msg = (struct UaeGuiMsg *) GetMsg (port))) {
	do_command (msg);
	ReplyMsg ((struct Message *) msg);
    }
}

static void guiport_exit (void)
{
    struct Message *msg;

    if (port) {
	Forbid ();
	RemPort (port);
	while ((msg = GetMsg (port)))
	    ReplyMsg (msg);
	Permit ();
	DeleteMsgPort (port);
	port = 0;
	tell_gui (UGR_EXIT);
	status = 0;
    }
}

void guiport_init (void)
{
    if (port || FindPort (UAE_PORTNAME))
	return;	/* a second E-UAE runs without GUI */
    if ((port = CreateMsgPort ())) {
	port->mp_Node.ln_Name = UAE_PORTNAME;
	port->mp_Node.ln_Pri  = 0;
	AddPort (port);
	atexit (guiport_exit);
    }
}
