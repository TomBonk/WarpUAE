/* Modified for WarpUAE, 2026-12-29 to 2026-12-30. See the git log or CHANGES-WarpUAE. */
 /*
  * UAE - The Un*x Amiga Emulator
  *
  * Joystick emulation for AmigaOS using lowlevel.library
  *
  * Copyright 1996, 1997 Samuel Devulder
  * Copyright 2003-2005 Richard Drummond
  */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "inputdevice.h"
#include "../gfx-amigaos/ami-input.h"

#include <libraries/lowlevel.h>
#include <proto/exec.h>
#include <utility/tagitem.h>
#include <proto/lowlevel.h>
#ifdef __WARPOS__
# include <proto/potgo.h>
# include <powerpc/powerpc.h>
# include <powerpc/powerpc_protos.h>
struct Node *PotgoBase;
extern void guiport_phase (int phase);	/* guiport.c */
#endif

struct Library *LowLevelBase;
struct LowLevelIFace *ILowLevel;

static unsigned int nr_joysticks;

#define MAX_BUTTONS  2
#define MAX_AXLES    2
#define FIRST_AXLE   0
#define FIRST_BUTTON 2

static int pad_bits;		/* PAD_xxx of all selected pads */


/*
 * The USB stacks add their game pads to ReadJoyPort(), normally to port 1.
 *
 * ReadJoyPort() allocates the POTGO bits of the port it reads. Those carry the
 * right and middle buttons, so reading port 0 takes the right mouse button
 * away from the whole system until the port is reinitialized. Therefore only
 * touch a port which has been selected as a joystick, and give it back.
 */
static int port_used[2];

#ifdef __WARPOS__
/*
 * The port is only looked at, as in the first UAE for the Amiga: the registers can be read
 * without changing anything. ReadJoyPort (1) is only for the pads of the USB stacks, which hook
 * themselves in there. It must not touch the port: it would search for a CD32 pad, switching
 * the lines of the port each time. So we take the POTGO bits before it can get them. Without
 * them it leaves the hardware alone.
 *
 * Never call SetJoyPortAttrs () or ReadJoyPort (0) of lowlevel.library 40: both take the
 * vertical blank server of gameport.device out and put an own one behind all others of its
 * priority, and there it stays. Drivers for wheel mice use the lines of the mouse buttons for
 * a moment in each frame, in a server of the same priority. So far gameport.device was in front
 * of them, now the buttons are read behind them, and the right mouse button is dead until the
 * next reboot.
 */
static struct {
    ULONG lowlevel;
    UWORD joydat[2], potgor, ciapra;
} volatile port_data;

/*	a1 = port_data, d0 = port, a6 = LowLevelBase
 *
 *	move.l	a2,-(sp)
 *	movea.l	a1,a2
 *	clr.l	(a2)
 *	tst.l	d0
 *	beq.s	.0
 *	jsr	_LVOReadJoyPort(a6)
 *	move.l	d0,(a2)
 * .0:
 *	move.w	$dff00a,4(a2)
 *	move.w	$dff00c,6(a2)
 *	move.w	$dff016,8(a2)
 *	clr.w	10(a2)
 *	move.b	$bfe001,11(a2)
 *	movea.l	(sp)+,a2
 *	rts
 */
static const UWORD read_port_68k[] __attribute__ ((aligned (4))) = {
    0x2f0a, 0x2449, 0x4292, 0x4a80, 0x6706, 0x4eae, 0xffe2, 0x2480,
    0x3579, 0x00df, 0xf00a, 0x0004, 0x3579, 0x00df, 0xf00c, 0x0006,
    0x3579, 0x00df, 0xf016, 0x0008, 0x426a, 0x000a, 0x1579, 0x00bf,
    0xe001, 0x000b, 0x245f, 0x4e75
};

#define POT_BITS(nr) ((nr) ? 0xf000 : 0x0f00)
#define POT_DATA(nr) ((nr) ? 0x5000 : 0x0500)	/* the other bits of a result mean nothing */
static UWORD pot_bits[2];
static int   port_ours[2];	/* or that of another program */

static int alloc_pot_bits (unsigned int nr)
{
    if (!PotgoBase && !(PotgoBase = (struct Node *) OpenResource ("potgo.resource")))
	return 0;
    pot_bits[nr] = AllocPotBits (POT_BITS (nr));
    if ((pot_bits[nr] & POT_DATA (nr)) == POT_DATA (nr)) {
	/* The lines of the second and third button have to be high to be read, once is enough */
	WritePotgo (POT_BITS (nr), POT_BITS (nr));
	return 1;
    }
    if (pot_bits[nr])
	FreePotBits (pot_bits[nr]);
    pot_bits[nr] = 0;
    return 0;
}

static void free_pot_bits (unsigned int nr)
{
    if (pot_bits[nr])
	FreePotBits (pot_bits[nr]);
    pot_bits[nr] = 0;
}

/* The same result as that of ReadJoyPort () */
static ULONG read_port (unsigned int nr)
{
    struct PPCArgs args;
    ULONG state;

    memset (&args, 0, sizeof args);
    args.PP_Code           = (APTR) read_port_68k;
    args.PP_Regs[PPREG_D0] = nr;
    args.PP_Regs[PPREG_A1] = (ULONG) &port_data;
    args.PP_Regs[PPREG_A6] = (ULONG) LowLevelBase;
    Run68K (&args);

    state = port_data.lowlevel;
    if ((state & JP_TYPE_MASK) != JP_TYPE_GAMECTLR)
	state = JP_TYPE_JOYSTK;		/* no USB pad */
    if (port_ours[nr]) {
	const UWORD dat = port_data.joydat[nr];
	const UWORD xor = dat ^ (dat >> 1);

	if (dat & 0x0002) state |= JPF_JOY_RIGHT;
	if (dat & 0x0200) state |= JPF_JOY_LEFT;
	if (xor & 0x0001) state |= JPF_JOY_DOWN;
	if (xor & 0x0100) state |= JPF_JOY_UP;
	if (!(port_data.ciapra & (nr ? 0x80 : 0x40)))     state |= JPF_BUTTON_RED;
	if (!(port_data.potgor & (nr ? 0x4000 : 0x0400))) state |= JPF_BUTTON_BLUE;
    }
    return state;
}
#else
# define read_port(nr) ReadJoyPort (nr)
# define free_pot_bits(nr)
#endif

static void release_port (unsigned int nr)
{
    if (LowLevelBase && port_used[nr]) {
	free_pot_bits (nr);
	write_log ("Joystick port %d given back\n", nr);
	port_used[nr] = 0;
    }
}

static int prepare_port (unsigned int nr)
{
#ifdef __WARPOS__
    /* gameport.device has the bits of port 0 and switches its lines on for the mouse. That is
     * just what a joystick needs. The lines of port 1 may do anything if they are not ours. */
    port_ours[nr] = alloc_pot_bits (nr) || nr == 0;
    if (port_ours[nr])
	write_log ("Joystick port %d in use\n", nr);
    else
	write_log ("Joystick port %d belongs to another program: only USB pads\n", nr);
#endif
    return 1;
}

static int port_wanted (unsigned int nr)
{
    return currprefs.jport0 == (int) (JSEM_JOYS + nr)
	|| currprefs.jport1 == (int) (JSEM_JOYS + nr);
}

static void close_joysticks (void);

static int init_joysticks (void)
{
    static int done_atexit;

    if (LowLevelBase)
	return 1;
    if (!done_atexit) {
	atexit (close_joysticks);
	done_atexit = 1;
    }

    LowLevelBase = (struct Library *) OpenLibrary ("lowlevel.library", 39);
#ifdef __amigaos4__
    if (LowLevelBase) {
	ILowLevel = (struct LowLevelIFace *)GetInterface (LowLevelBase, "main", 1, NULL);
	if (!ILowLevel) {
	    CloseLibrary (LowLevelBase);
	    LowLevelBase = 0;
	}
    }
#endif

    if (!LowLevelBase) {
	write_log ("No lowlevel.library: no joysticks\n");
	nr_joysticks = 0;
	return 0;
    }
    nr_joysticks = 2;
    return 1;
}

static void close_joysticks (void)
{
    if (LowLevelBase) {
	release_port (0);
	release_port (1);
	CloseLibrary (LowLevelBase);
	LowLevelBase = 0;
    }
}

static int acquire_joy (unsigned int num, int flags)
{
    return 1;
}

static void unacquire_joy (unsigned int num)
{
}

static void read_joy (unsigned int nr)
{
    if (!port_wanted (nr)) {
	release_port (nr);
	return;
    }
    if (LowLevelBase != NULL) {
	ULONG state, type;

	if (!port_used[nr] && !prepare_port (nr))
	    return;
#ifdef __WARPOS__
	if (!port_used[nr])
	    guiport_phase (2);
#endif
	port_used[nr] = 1;
	state = read_port (nr);
	type  = state & JP_TYPE_MASK;

	if (type == JP_TYPE_JOYSTK || type == JP_TYPE_GAMECTLR) {
	    int x = 0, y = 0;

	    if (state & JPF_JOY_UP)
		y = -1;
	    else if (state & JPF_JOY_DOWN)
		y = 1;
	    if (state & JPF_JOY_LEFT)
		x = -1;
	    else if (state & JPF_JOY_RIGHT)
		x = 1;

	    setjoystickstate (nr, 0, x, 1);
	    setjoystickstate (nr, 1, y, 1);

	    setjoybuttonstate (nr, 0, state & JPF_BUTTON_RED);
	    setjoybuttonstate (nr, 1, state & JPF_BUTTON_BLUE);

	    pad_bits |= ((state & JP_TYPE_MASK) != JP_TYPE_GAMECTLR ? 0
			     : ((state & JPF_BUTTON_GREEN)   ? 1 << PAD_GREEN   : 0)
			     | ((state & JPF_BUTTON_YELLOW)  ? 1 << PAD_YELLOW  : 0)
			     | ((state & JPF_BUTTON_PLAY)    ? 1 << PAD_PLAY    : 0)
			     | ((state & JPF_BUTTON_REVERSE) ? 1 << PAD_REVERSE : 0)
			     | ((state & JPF_BUTTON_FORWARD) ? 1 << PAD_FORWARD : 0));
	}
    }
}

static void read_joysticks (void)
{
    pad_bits = 0;
    read_joy (0);
    read_joy (1);
    ami_pad_buttons (pad_bits);
}

static unsigned int get_joystick_num (void)
{
    return nr_joysticks;
}

static const char *get_joystick_name (unsigned int joy)
{
    static char name[16];
    sprintf (name, "Joy port %d", joy);
    return name;
}

static unsigned int get_joystick_widget_num (unsigned int joy)
{
    return MAX_AXLES + MAX_BUTTONS;
}

static int get_joystick_widget_type (unsigned int joy, unsigned int num, char *name, uae_u32 *code)
{
    if (num >= MAX_AXLES && num < MAX_AXLES+MAX_BUTTONS) {
	if (name)
	    sprintf (name, "Button %d", num + 1 - MAX_AXLES);
	return IDEV_WIDGET_BUTTON;
    } else if (num < MAX_AXLES) {
	if (name)
	    sprintf (name, "Axis %d", num + 1);
	return IDEV_WIDGET_AXIS;
    }
    return IDEV_WIDGET_NONE;
}

static int get_joystick_widget_first (unsigned int joy, int type)
{
    switch (type) {
	case IDEV_WIDGET_BUTTON:
	    return FIRST_BUTTON;
	case IDEV_WIDGET_AXIS:
	    return FIRST_AXLE;
    }

    return -1;
}

struct inputdevice_functions inputdevicefunc_joystick = {
    init_joysticks,
    close_joysticks,
    acquire_joy,
    unacquire_joy,
    read_joysticks,
    get_joystick_num,
    get_joystick_name,
    get_joystick_widget_num,
    get_joystick_widget_type,
    get_joystick_widget_first
};

/*
 * Set default inputdevice config for Amiga joysticks
 */
void input_get_default_joystick (struct uae_input_device *uid)
{
    unsigned int i, port;

    for (i = 0; i < nr_joysticks; i++) {
	port = i & 1;
	uid[i].eventid[ID_AXIS_OFFSET + 0][0]   = port ? INPUTEVENT_JOY2_HORIZ : INPUTEVENT_JOY1_HORIZ;
	uid[i].eventid[ID_AXIS_OFFSET + 1][0]   = port ? INPUTEVENT_JOY2_VERT  : INPUTEVENT_JOY1_VERT;
	uid[i].eventid[ID_BUTTON_OFFSET + 0][0] = port ? INPUTEVENT_JOY2_FIRE_BUTTON : INPUTEVENT_JOY1_FIRE_BUTTON;
	uid[i].eventid[ID_BUTTON_OFFSET + 1][0] = port ? INPUTEVENT_JOY2_2ND_BUTTON  : INPUTEVENT_JOY1_2ND_BUTTON;
	uid[i].eventid[ID_BUTTON_OFFSET + 2][0] = port ? INPUTEVENT_JOY2_3RD_BUTTON  : INPUTEVENT_JOY1_3RD_BUTTON;
    }
    uid[0].enabled = 1;
}
