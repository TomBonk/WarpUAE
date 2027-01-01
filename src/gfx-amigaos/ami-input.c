/*
 * E-UAE - The portable Amiga emulator
 *
 * Remapping of keys and of the additional buttons of a CD32 pad
 *
 *   amiga.keymap=45:fire2,40:49      from:to, from is a raw key code
 *   amiga.pad_buttons=40,none,...    for green, yellow, play, reverse, forward
 *
 * "to" is a raw key code (all codes are hexadecimal) or one of the names below.
 */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "inputdevice.h"
#include "memory.h"
#ifdef CD32
# include "akiko.h"
#endif
#include "ami-input.h"

#define NOTHING -1
#define ACTION  0x100

static const struct { const char *name; int event, autofire; } actions[] = {
    { "up1",    INPUTEVENT_JOY1_UP },    { "down1",  INPUTEVENT_JOY1_DOWN },
    { "left1",  INPUTEVENT_JOY1_LEFT },  { "right1", INPUTEVENT_JOY1_RIGHT },
    { "fire1",  INPUTEVENT_JOY1_FIRE_BUTTON },
    { "second1", INPUTEVENT_JOY1_2ND_BUTTON }, { "third1", INPUTEVENT_JOY1_3RD_BUTTON },
    { "auto1",  INPUTEVENT_JOY1_FIRE_BUTTON, 1 },
    { "up2",    INPUTEVENT_JOY2_UP },    { "down2",  INPUTEVENT_JOY2_DOWN },
    { "left2",  INPUTEVENT_JOY2_LEFT },  { "right2", INPUTEVENT_JOY2_RIGHT },
    { "fire2",  INPUTEVENT_JOY2_FIRE_BUTTON },
    { "second2", INPUTEVENT_JOY2_2ND_BUTTON }, { "third2", INPUTEVENT_JOY2_3RD_BUTTON },
    { "auto2",  INPUTEVENT_JOY2_FIRE_BUTTON, 1 },
    /* one key to leave the emulator, e.g. amiga.keymap=59:quit for F10 */
    { "quit",   INPUTEVENT_SPC_QUIT },
    /* CD32 pad; the first five in the order of PAD_xxx */
    { "green2", INPUTEVENT_JOY2_CD32_GREEN }, { "yellow2", INPUTEVENT_JOY2_CD32_YELLOW },
    { "play2",  INPUTEVENT_JOY2_CD32_PLAY },
    { "reverse2", INPUTEVENT_JOY2_CD32_RWD }, { "forward2", INPUTEVENT_JOY2_CD32_FFW },
    { "red2",   INPUTEVENT_JOY2_CD32_RED },   { "blue2",  INPUTEVENT_JOY2_CD32_BLUE },
};
#define ACTIONS (sizeof actions / sizeof *actions)
#define CD32_PAD (ACTION + ACTIONS - 7)

/* The other buttons of the pad when the numeric pad is the joystick of a CD32 */
static int cd32_key (int code)
{
#ifdef CD32
    if (cd32_enabled && JSEM_ISNUMPAD (1, &currprefs))
	switch (code) {
	    case 0x3d: return CD32_PAD + PAD_GREEN;	/* 7 */
	    case 0x3f: return CD32_PAD + PAD_YELLOW;	/* 9 */
	    case 0x5c: return CD32_PAD + PAD_PLAY;	/* / */
	    case 0x1d: return CD32_PAD + PAD_REVERSE;	/* 1 */
	    case 0x1f: return CD32_PAD + PAD_FORWARD;	/* 3 */
	    case 0x3c: return CD32_PAD + 6;		/* . is blue */
	}
#endif
    return NOTHING;
}

static short keymap[128];
static short padmap[PAD_BUTTONS];
static int   pad_state;
static char  last_keymap[512] = "?", last_padmap[64] = "?";

static int parse_target (const char **s)
{
    char word[16];
    unsigned int n = 0, i;
    char *end;
    long v;

    while (**s && **s != ',') {
	if (n < sizeof word - 1)
	    word[n++] = **s;
	(*s)++;
    }
    word[n] = 0;
    if (**s)
	(*s)++;
    for (i = 0; i < ACTIONS; i++)
	if (!strcasecmp (word, actions[i].name))
	    return ACTION + i;
    v = strtol (word, &end, 16);
    return end == word || *end || v < 0 || v > 127 ? NOTHING : v;
}

static void do_action (int target, int state)
{
    if (target >= ACTION) {
	const int i = target - ACTION;
	handle_input_event (actions[i].event, state, 1, actions[i].autofire);
    } else if (target != NOTHING)
	inputdevice_do_keyboard (target, state);
}

static void check_maps (void)
{
    const char *s;
    int i;

    if (strcmp (last_keymap, currprefs.amiga_keymap)) {
	/* no key may stay pressed under its old name */
	inputdevice_release_all_keys ();
	strcpy (last_keymap, currprefs.amiga_keymap);
	for (i = 0; i < 128; i++)
	    keymap[i] = i;
	for (s = currprefs.amiga_keymap; *s; ) {
	    char *end;
	    long from = strtol (s, &end, 16);

	    if (*end != ':' || from < 0 || from > 127) {
		write_log ("Bad key map: %s\n", s);
		break;
	    }
	    s = end + 1;
	    keymap[from] = parse_target (&s);
	}
    }
    if (strcmp (last_padmap, currprefs.amiga_padmap)) {
	strcpy (last_padmap, currprefs.amiga_padmap);
	s = currprefs.amiga_padmap;
	for (i = 0; i < PAD_BUTTONS; i++)
	    padmap[i] = *s ? parse_target (&s) : NOTHING;
    }
}

/* Between pressing and releasing the map may change */
void ami_key (int code, int state)
{
    static short pressed[128];	/* target + 1 */

    check_maps ();
    code &= 127;
    if (state) {
	int target = keymap[code];

	if (target == code && cd32_key (code) != NOTHING)
	    target = cd32_key (code);
	do_action (target, 1);
	pressed[code] = target + 1;
    } else {
	do_action (pressed[code] ? pressed[code] - 1 : keymap[code], 0);
	pressed[code] = 0;
    }
}

/* buttons: one bit for each PAD_xxx */
void ami_pad_buttons (int buttons)
{
    static short pressed[PAD_BUTTONS];
    int changed = buttons ^ pad_state, i;

    if (!changed)
	return;
    pad_state = buttons;
    check_maps ();
    for (i = 0; i < PAD_BUTTONS; i++)
	if (changed & (1 << i)) {
	    if (buttons & (1 << i)) {
		pressed[i] = padmap[i];
#ifdef CD32
		if (cd32_enabled && pressed[i] == NOTHING)
		    pressed[i] = CD32_PAD + i;
#endif
	    }
	    do_action (pressed[i], (buttons >> i) & 1);
	}
}
