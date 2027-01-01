/*
 * E-UAE - The portable Amiga emulator
 *
 * MUI GUI for the AmigaOS versions. A separate 68k program: it edits config
 * files, starts E-UAE and talks to it through a message port while it runs
 * (see src/od-amiga/guiport.h). Needs MUI 3.8 and OS 3.0.
 */

#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <libraries/asl.h>
#include <libraries/iffparse.h>
#include <libraries/mui.h>

#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/utility.h>
#include <proto/muimaster.h>
#include <proto/graphics.h>
#include <devices/ahi.h>
#include <proto/ahi.h>
#include <clib/alib_protos.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "guiport.h"
#include "icons.h"

#define VERSION "0.8.2"

/*
 * What the emulator this GUI comes with was built with. Settings which cannot
 * work are shown, but disabled.
 */
#ifndef HAVE_AGA
# define HAVE_AGA 0
#endif
#ifndef HAVE_SOUND
# define HAVE_SOUND 0
#endif
#ifndef HAVE_AUTOCONFIG	/* fast RAM and hard drives */
# define HAVE_AUTOCONFIG 0
#endif

#define NOT_BUILT "\33cNot supported by this build of WarpUAE."

/* The startup code ignores __stack, so main() swaps the stack itself */
#define STACK_SIZE 65536
#define STACK_FILL 0xA5
static const char version_tag[] __attribute__ ((used)) = "$VER: uaegui " VERSION " (" __DATE__ ")";

struct Library *MUIMasterBase;

#define MAXPATH 256
#define DEFAULT_CONFIG "PROGDIR:current.uaerc"
#define PREFS_FILE     "PROGDIR:uaegui.prefs"
#define LOG_FILE       "PROGDIR:uaegui.log"

/***************************************************************************
 * The configuration: an ordered list of option=value lines. Lines the GUI
 * knows nothing about are kept.
 */

struct Line {
    struct Line *next;
    char *key;
    char *value;
};

static struct Line *config;	/* what is being edited */
static struct Line *running;	/* what the running E-UAE has been told */
static struct Line *prefs;	/* settings of the GUI itself */

static char *dupstr (const char *s)
{
    char *d = malloc (strlen (s) + 1);
    if (d)
	strcpy (d, s);
    return d;
}

static void free_lines (struct Line **list)
{
    struct Line *l;
    while ((l = *list)) {
	*list = l->next;
	free (l->key);
	free (l->value);
	free (l);
    }
}

static void add_line (struct Line **list, const char *key, const char *value)
{
    struct Line *l = malloc (sizeof *l);
    if (!l)
	return;
    l->next  = NULL;
    l->key   = dupstr (key);
    l->value = dupstr (value);
    if (!l->key || !l->value) {
	free (l->key);
	free (l->value);
	free (l);
	return;
    }
    while (*list)
	list = &(*list)->next;
    *list = l;
}

static struct Line *find_line (struct Line *l, const char *key)
{
    while (l && Stricmp ((STRPTR) l->key, (STRPTR) key))
	l = l->next;
    return l;
}

static const char *get_line (struct Line *list, const char *key, const char *def)
{
    struct Line *l = find_line (list, key);
    return l ? l->value : def;
}

static void set_line (struct Line **list, const char *key, const char *value)
{
    struct Line *l = find_line (*list, key);
    char *v;

    if (!l)
	add_line (list, key, value);
    else if (strcmp (l->value, value) && (v = dupstr (value))) {
	free (l->value);
	l->value = v;
    }
}

static void copy_lines (struct Line **to, struct Line *from)
{
    free_lines (to);
    for (; from; from = from->next)
	add_line (to, from->key, from->value);
}

static char *trim (char *s)
{
    char *e;
    while (*s == ' ' || *s == '\t')
	s++;
    e = s + strlen (s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n'))
	*--e = 0;
    return s;
}

static int load_lines (struct Line **list, const char *name)
{
    char buf[1024], *v;
    BPTR f = Open ((STRPTR) name, MODE_OLDFILE);

    if (!f)
	return 0;
    free_lines (list);
    while (FGets (f, buf, sizeof buf - 1)) {
	char *k = trim (buf);
	if (*k == ';' || *k == '#' || !(v = strchr (k, '=')))
	    continue;
	*v++ = 0;
	add_line (list, trim (k), trim (v));
    }
    Close (f);
    return 1;
}

static int save_lines (struct Line *l, const char *name)
{
    BPTR f = Open ((STRPTR) name, MODE_NEWFILE);
    int ok = 1;

    if (!f)
	return 0;
    for (; l; l = l->next)
	if (FPuts (f, l->key) || FPuts (f, "=") || FPuts (f, l->value) || FPuts (f, "\n"))
	    ok = 0;
    if (!Close (f))
	ok = 0;
    return ok;
}

#define cfg_get(key, def) get_line (config, key, def)
#define cfg_set(key, val) set_line (&config, key, val)

/***************************************************************************
 * MUI objects
 */

static Object *app, *win;
static Object *tree, *pages;
static Object *bt_reset, *bt_quit, *bt_start, *bt_cancel, *bt_help;

/* Paths */
static Object *st_rompath, *st_floppypath, *st_confpath, *st_uae;
static Object *bt_rompath, *bt_floppypath, *bt_confpath, *bt_uae;

/* Quickstart */
static Object *cy_model, *ck_ntsc[2], *sl_compat, *tx_qsrom, *ck_quickstart;
static Object *gr_conf;

/* Configurations */
static Object *lv_conf, *li_conf, *st_confname, *st_confdesc;
static Object *bt_confload, *bt_confsave, *bt_confdel;

/* ROM */
static Object *st_rom, *bt_rom, *tx_rominfo, *lv_roms, *li_roms, *bt_romscan;

/* Drives: set 0 is on the Quickstart page (DF0-DF1), set 1 on Floppy drives */
static struct Drive {
    Object *enable, *type, *select, *wprot, *info, *eject, *file;
} drv[2][4];

/* Hard drives */
static Object *lv_hd, *li_hd, *bt_hddir, *bt_hdfile, *bt_hdnew, *cy_hdsize, *bt_hddel;
static Object *gr_hd, *st_hddev, *st_hdvol, *st_hdpath, *bt_hdpath, *ck_hdwrite, *st_hdpri;
static Object *st_hdsec, *st_hdsurf, *st_hdres, *st_hdblk;

/* Simple settings, see the table below */
static Object *cy_cpu, *ra_speed, *ck_compat, *ck_mmu, *ck_cycle, *ck_blitcycle;
static Object *ra_chipset, *cy_collision, *ck_immblit;
static Object *cy_chip, *cy_slow, *cy_fast, *cy_z3;
static Object *cy_fspeed;
static Object *st_width, *st_height, *cy_screen, *cy_frame, *ck_lores, *cy_linemode;
static Object *ck_aspect, *ck_hcenter, *ck_vcenter, *ck_leds, *ck_dither;
static Object *cy_rtg, *cy_scaling, *sl_volume, *sl_separation, *ck_drvsound, *sl_drvvolume;
static Object *st_ext, *bt_ext, *bt_extdel, *tx_extinfo;
static Object *st_cd, *bt_cd, *bt_cddel, *tx_cdinfo, *cy_cdspeed, *ck_scsi, *st_nvram, *bt_nvram;
static Object *st_cart, *bt_cart, *bt_cartdel, *bt_freeze, *tx_cartinfo, *bt_stload, *bt_stsave;
static Object *ck_smooth, *ck_follow, *cy_auto0, *cy_auto1, *cy_autorate, *bt_shot;
static Object *lv_swap, *li_swap, *bt_swapadd, *bt_swapdel, *bt_swapdf[4];
static Object *cy_adfsize, *cy_adffs, *st_adfname, *bt_adfnew;
static Object *lv_maps, *li_maps, *lv_targets, *li_targets, *cy_mapsrc, *tx_mapkey;
static Object *bt_mapkey, *bt_mapadd, *bt_mapdel;
static Object *st_scrsize, *cy_scanlines;
static Object *tx_scrmode, *bt_scrmode, *bt_scrauto, *tx_ahimode, *bt_ahimode;
static Object *cy_sound, *cy_channels, *cy_freq, *cy_interpol, *cy_latency;
static Object *cy_port0, *cy_port1;
static Object *ck_illegal;

enum {
    ID_TREE = 1, ID_RESET, ID_QUIT, ID_START, ID_CANCEL, ID_HELP, ID_HIDDEN, ID_AGAIN,
    ID_ROMPATH, ID_FLOPPYPATH, ID_CONFPATH, ID_UAE, ID_PATHS,
    ID_MODEL, ID_CONF, ID_COMPAT, ID_QUICKSTART,
    ID_CONFPICK, ID_CONFLOAD, ID_CONFDBL, ID_CONFSAVE, ID_CONFDEL,
    ID_ROMSEL, ID_ROMSTR, ID_ROMPICK, ID_ROMSCAN,
    ID_NTSC0, ID_NTSC1,
    ID_SCRMODE, ID_SCRAUTO, ID_AHIMODE,
    ID_EXTSEL, ID_EXTSTR, ID_EXTDEL, ID_CDSEL, ID_CDSTR, ID_CDDEL, ID_NVSEL,
    ID_CARTSEL, ID_CARTSTR, ID_CARTDEL, ID_FREEZE, ID_STLOAD, ID_STSAVE, ID_SHOT,
    ID_SWAPADD, ID_SWAPDEL, ID_SWAPDBL, ID_SWAPDF0, ID_SWAPDF1, ID_SWAPDF2, ID_SWAPDF3, ID_ADFNEW,
    ID_MAPKEY, ID_MAPADD, ID_MAPDEL,
    ID_HDPICK, ID_HDDIR, ID_HDFILE, ID_HDNEW, ID_HDDEL, ID_HDPATH, ID_HDEDIT,
    ID_DRIVE = 100	/* + set * 64 + drive * 8 + DRV_xxx */
};
enum { DRV_ENABLE, DRV_TYPE, DRV_SELECT, DRV_WPROT, DRV_INFO, DRV_EJECT, DRV_FILE };

enum {
    PAGE_ABOUT, PAGE_PATHS, PAGE_QUICKSTART, PAGE_CONFIGS, PAGE_CPU, PAGE_CHIPSET,
    PAGE_ROM, PAGE_RAM, PAGE_FLOPPY, PAGE_HARD, PAGE_DISPLAY, PAGE_SOUND,
    PAGE_PORTS, PAGE_MISC, PAGE_SWAPPER, PAGE_KEYS, PAGE_CD
};

static struct TreeEntry {
    const char *name;
    int level, icon, page;
} tree_entries[] = {
    { "\33bSettings",      0, ICON_GROUP,    PAGE_ABOUT },
    { "About",             1, ICON_INFO,     PAGE_ABOUT },
    { "Paths",             1, ICON_FOLDER,   PAGE_PATHS },
    { "Quickstart",        1, ICON_PLAY,     PAGE_QUICKSTART },
    { "Configurations",    1, ICON_LIST,     PAGE_CONFIGS },
    { "\33bHardware",      1, ICON_GROUP,    PAGE_CPU },
    { "CPU and FPU",       2, ICON_CHIP,     PAGE_CPU },
    { "Chipset",           2, ICON_CHIP,     PAGE_CHIPSET },
    { "ROM",               2, ICON_ROM,      PAGE_ROM },
    { "RAM",               2, ICON_ROM,      PAGE_RAM },
    { "Floppy drives",     2, ICON_FLOPPY,   PAGE_FLOPPY },
    { "Disk swapper",      2, ICON_FLOPPY,   PAGE_SWAPPER },
    { "Hard drives",       2, ICON_HDD,      PAGE_HARD },
    { "CD drive",          2, ICON_HDD,      PAGE_CD },
    { "\33bHost",          1, ICON_GROUP,    PAGE_DISPLAY },
    { "Display",           2, ICON_MONITOR,  PAGE_DISPLAY },
    { "Sound",             2, ICON_SPEAKER,  PAGE_SOUND },
    { "Game ports",        2, ICON_JOYSTICK, PAGE_PORTS },
    { "Key map",           2, ICON_JOYSTICK, PAGE_KEYS },
    { "Miscellaneous",     2, ICON_MISC,     PAGE_MISC },
};
#define TREE_COUNT (sizeof tree_entries / sizeof tree_entries[0])
static struct TreeEntry *tree_source[TREE_COUNT + 1];
#define TREE_ABOUT      1
#define TREE_QUICKSTART 3

/***************************************************************************
 * Settings which map one gadget to one config option
 */

/* K_ONOFF is a check mark for 1 and 0. K_LEVEL is a slider in percent for an
 * option which is an attenuation, K_TENTH one in steps of 10%. */
enum { K_CHECK, K_CYCLE, K_RADIO, K_STRING, K_ONOFF, K_LEVEL, K_TENTH };

static const char *cpu_names[]  = { "68000", "68010", "68EC020", "68020", "68EC020 + 68881 FPU", "68020 + 68881 FPU",
				    "68030", "68030 + 68882 FPU", "68040", "68060", NULL };
static const char *cpu_vals[]   = { "68000", "68010", "68ec020", "68020", "68ec020/68881", "68020/68881",
				    "68030", "68030/68882", "68040", "68060", NULL };
static const char *speed_names[]= { "Fastest possible", "Approximate original speed", NULL };
static const char *speed_vals[] = { "max", "real", NULL };
static const char *cs_names[]   = { "OCS", "ECS Agnus", "ECS Denise", "Full ECS", HAVE_AGA ? "AGA" : NULL, NULL };
static const char *cs_vals[]    = { "ocs", "ecs_agnus", "ecs_denise", "ecs", "aga", NULL };
static const char *coll_names[] = { "None", "Sprites only", "Sprites and Sprites vs. Playfield", "Full", NULL };
static const char *coll_vals[]  = { "none", "sprites", "playfields", "full", NULL };
static const char *chip_names[] = { "256 KB", "512 KB", "1 MB", "2 MB", "4 MB", "8 MB", NULL };
static const char *chip_vals[]  = { "0", "1", "2", "4", "8", "16", NULL };
static const char *slow_names[] = { "None", "512 KB", "1 MB", "1.75 MB", NULL };
static const char *slow_vals[]  = { "0", "2", "4", "7", NULL };
static const char *fast_names[] = { "None", "1 MB", "2 MB", "4 MB", "8 MB", NULL };
static const char *fast_vals[]  = { "0", "1", "2", "4", "8", NULL };
static const char *z3_names[]   = { "None", "16 MB", "32 MB", "64 MB", "128 MB", "256 MB", NULL };
static const char *z3_vals[]    = { "0", "16", "32", "64", "128", "256", NULL };
static const char *rtg_names[]  = { "None", "1 MB", "2 MB", "4 MB", "8 MB", "16 MB", "32 MB", NULL };
static const char *rtg_vals[]   = { "0", "1", "2", "4", "8", "16", "32", NULL };
static const char *cds_names[]  = { "As the real drive", "As fast as possible", NULL };
static const char *cds_vals[]   = { "100", "0", NULL };
static const char *scl_names[]  = { "None", "Whole multiples only", "As large as possible", "Fill the screen", NULL };
static const char *scl_vals[]   = { "none", "integer", "fit", "stretch", NULL };
static const char *scn_names[]  = { "Off", "Hard 25%", "Hard 50%", "Hard 75%", "Blended light", "Blended", "Blended strong", NULL };
static const char *scn_vals[]   = { "off", "25", "50", "75", "blendlight", "blend", "blendstrong", NULL };
static const char *fsp_names[]  = { "100% (compatible)", "200%", "400%", "800%", "Turbo", NULL };
static const char *fsp_vals[]   = { "100", "200", "400", "800", "0", NULL };
static const char *scr_names[]  = { "Window on Workbench", "Own screen", "Ask for screen mode", NULL };
static const char *scr_vals[]   = { "public", "custom", "ask", NULL };
static const char *frm_names[]  = { "Every frame", "Every 2nd frame", "Every 3rd frame", "Every 4th frame", "Every 5th frame", NULL };
static const char *frm_vals[]   = { "1", "2", "3", "4", "5", NULL };
static const char *lin_names[]  = { "Normal", "Double", "Every 2nd black", NULL };
static const char *lin_vals[]   = { "none", "double", "scanlines", NULL };
static const char *snd_names[]  = { "Disabled", "Disabled, but emulated", "Enabled", "Enabled, 100% accurate", NULL };
static const char *snd_vals[]   = { "none", "interrupts", "normal", "exact", NULL };
static const char *chn_names[]  = { "Mono", "Stereo", NULL };
static const char *chn_vals[]   = { "mono", "stereo", NULL };
static const char *frq_names[]  = { "11025 Hz", "22050 Hz", "44100 Hz", "48000 Hz", NULL };
static const char *frq_vals[]   = { "11025", "22050", "44100", "48000", NULL };
static const char *lat_names[]  = { "Automatic", "50 ms", "75 ms", "100 ms", "150 ms", "200 ms", "250 ms", "350 ms", NULL };
static const char *lat_vals[]   = { "0", "50", "75", "100", "150", "200", "250", "350", NULL };
static const char *int_names[]  = { "Disabled", "RH", "Crux", "Sinc", NULL };
static const char *int_vals[]   = { "none", "rh", "crux", "sinc", NULL };
static const char *prt_names[]  = { "<none>", "Mouse", "Joystick in joystick port", "Joystick in mouse port",
				    "Keyboard: numeric pad", "Keyboard: cursor keys", "Keyboard: T/F/H/B", NULL };
static const char *prt_vals[]   = { "none", "mouse", "joy1", "joy0", "kbd1", "kbd2", "kbd3", NULL };
static const char *aut_names[]  = { "No autofire", "Fire button", "2nd button", NULL };
static const char *aut_vals[]   = { "none", "fire", "second", NULL };
static const char *rate_names[] = { "Slow", "Normal", "Fast", "Very fast", NULL };
static const char *rate_vals[]  = { "10", "5", "3", "2", NULL };
static const char *typ_names[]  = { "3.5\" DD", "3.5\" HD", "5.25\" SD", "Disabled", NULL };
static const char *typ_vals[]   = { "0", "1", "2", "-1", NULL };

/* An option may be listed for several gadgets, the first one is read back */
static struct Setting {
    const char  *key;
    Object     **obj;
    int          kind;
    const char **vals;
    const char  *def;
    int          reset;		/* changing it needs a hard reset */
    LONG         shown;		/* what the gadget was set to, -1: value unknown */
} settings[] = {
    { "cpu_type",              &cy_cpu,       K_CYCLE,  cpu_vals,   "68000", 1 },
    { "cpu_speed",             &ra_speed,     K_RADIO,  speed_vals, "real" },
    { "cpu_compatible",        &ck_compat,    K_CHECK,  NULL,       "false" },
    { "cpu_mmu",               &ck_mmu,       K_CHECK,  NULL,       "false" },
    { "cpu_cycle_exact",       &ck_cycle,     K_CHECK,  NULL,       "false" },
    { "blitter_cycle_exact",   &ck_blitcycle, K_CHECK,  NULL,       "false" },
    { "chipset",               &ra_chipset,   K_RADIO,  cs_vals,    "ocs", 1 },
    { "collision_level",       &cy_collision, K_CYCLE,  coll_vals,  "sprites" },
    { "immediate_blits",       &ck_immblit,   K_CHECK,  NULL,       "false" },
    { "chipmem_size",          &cy_chip,      K_CYCLE,  chip_vals,  "1", 1 },
    { "bogomem_size",          &cy_slow,      K_CYCLE,  slow_vals,  "2", 1 },
    { "fastmem_size",          &cy_fast,      K_CYCLE,  fast_vals,  "0", 1 },
    { "z3mem_size",            &cy_z3,        K_CYCLE,  z3_vals,    "0", 1 },
    { "gfxcard_size",          &cy_rtg,       K_CYCLE,  rtg_vals,   "0", 1 },
    { "floppy0sound",          &ck_drvsound,  K_ONOFF,  NULL,       "0" },
    { "floppy_volume",         &sl_drvvolume, K_LEVEL,  NULL,       "33" },
    { "floppy_speed",          &cy_fspeed,    K_CYCLE,  fsp_vals,   "100" },
    { "gfx_width",             &st_width,     K_STRING, NULL,       "720" },
    { "gfx_height",            &st_height,    K_STRING, NULL,       "568" },
    { "amiga.screen_type",     &cy_screen,    K_CYCLE,  scr_vals,   "public" },
    { "amiga.screen_size",     &st_scrsize,   K_STRING, NULL,       "" },
    { "amiga.scanlines",       &cy_scanlines, K_CYCLE,  scn_vals,   "off" },
    { "amiga.scaling",         &cy_scaling,   K_CYCLE,  scl_vals,   "none" },
    { "amiga.smooth",          &ck_smooth,    K_CHECK,  NULL,       "false" },
    { "gfx_framerate",         &cy_frame,     K_CYCLE,  frm_vals,   "1" },
    { "gfx_lores",             &ck_lores,     K_CHECK,  NULL,       "false" },
    { "gfx_linemode",          &cy_linemode,  K_CYCLE,  lin_vals,   "double" },
    { "gfx_correct_aspect",    &ck_aspect,    K_CHECK,  NULL,       "false" },
    { "gfx_center_horizontal", &ck_hcenter,   K_CHECK,  NULL,       "smart" },
    { "gfx_center_vertical",   &ck_vcenter,   K_CHECK,  NULL,       "smart" },
    { "show_leds",             &ck_leds,      K_CHECK,  NULL,       "true" },
    { "amiga.use_dither",      &ck_dither,    K_CHECK,  NULL,       "true" },
    { "sound_output",          &cy_sound,     K_CYCLE,  snd_vals,   HAVE_SOUND ? "exact" : "none" },
    { "sound_channels",        &cy_channels,  K_CYCLE,  chn_vals,   "stereo" },
    { "sound_frequency",       &cy_freq,      K_CYCLE,  frq_vals,   "44100" },
    { "sound_interpol",        &cy_interpol,  K_CYCLE,  int_vals,   "none" },
    { "sound_volume",          &sl_volume,    K_LEVEL,  NULL,       "0" },
    { "sound_stereo_separation", &sl_separation, K_TENTH, NULL,     "7" },
    { "sound_latency",         &cy_latency,   K_CYCLE,  lat_vals,   "0" },
    { "cd_speed",              &cy_cdspeed,   K_CYCLE,  cds_vals,   "100" },
    { "scsi",                  &ck_scsi,      K_CHECK,  NULL,       "false", 1 },
    { "flash_file",            &st_nvram,     K_STRING, NULL,       "", 1 },
    { "joyport0",              &cy_port0,     K_CYCLE,  prt_vals,   "mouse" },
    { "joyport1",              &cy_port1,     K_CYCLE,  prt_vals,   "kbd1" },
    { "joyport0_autofire",     &cy_auto0,     K_CYCLE,  aut_vals,   "none" },
    { "joyport1_autofire",     &cy_auto1,     K_CYCLE,  aut_vals,   "none" },
    { "input.autofire",        &cy_autorate,  K_CYCLE,  rate_vals,  "10" },
    { "amiga.mouse_follow",    &ck_follow,    K_CHECK,  NULL,       "false" },
    { "log_illegal_mem",       &ck_illegal,   K_CHECK,  NULL,       "false" },
    { NULL }
};

static LONG xget (Object *o, ULONG attr)
{
    ULONG v = 0;
    get (o, attr, &v);
    return v;
}

static const char *strget (Object *o)
{
    const char *s = (const char *) xget (o, MUIA_String_Contents);
    return s ? s : "";
}

/* smart/simple centering is just "on" for the GUI */
static const char *check_true (const char *key)
{
    return strncmp (key, "gfx_center", 10) ? "true" : "smart";
}

static int is_true (const char *v)
{
    return Stricmp ((STRPTR) v, "false") && Stricmp ((STRPTR) v, "no")
	&& Stricmp ((STRPTR) v, "none") && strcmp (v, "0");
}

static LONG find_val (const char **vals, const char *v)
{
    LONG i;
    for (i = 0; vals[i]; i++)
	if (!Stricmp ((STRPTR) vals[i], (STRPTR) v))
	    return i;
    return -1;
}

static ULONG setting_attr (const struct Setting *s)
{
    return s->kind == K_CHECK || s->kind == K_ONOFF ? MUIA_Selected
	 : s->kind == K_LEVEL || s->kind == K_TENTH ? MUIA_Numeric_Value
	 : s->kind == K_CYCLE ? MUIA_Cycle_Active
	 : s->kind == K_RADIO ? MUIA_Radio_Active : MUIA_String_Contents;
}

static void settings_to_gui (void)
{
    struct Setting *s;

    for (s = settings; s->key; s++) {
	const char *v = cfg_get (s->key, s->def);

	if (s->kind == K_STRING)
	    nnset (*s->obj, MUIA_String_Contents, (ULONG) v);
	else {
	    if (s->kind == K_CHECK || s->kind == K_ONOFF)
		s->shown = is_true (v);
	    else if (s->kind == K_LEVEL)
		s->shown = atoi (v) < 0 ? 100 : atoi (v) > 100 ? 0 : 100 - atoi (v);
	    else if (s->kind == K_TENTH)
		s->shown = atoi (v) < 0 ? 0 : atoi (v) > 10 ? 10 : atoi (v);
	    else {
		s->shown = find_val (s->vals, v);
		if (s->vals == cs_vals && s->shown == 4 && !HAVE_AGA)
		    s->shown = -1;
	    }
	    nnset (*s->obj, setting_attr (s), s->shown < 0 ? 0 : s->shown);
	}
    }
}

/* Only options which the user has changed or which are missing are written, so
 * values the GUI does not offer survive. */
static void gui_to_settings (void)
{
    struct Setting *s;

    for (s = settings; s->key; s++) {
	if (s->kind == K_STRING) {
	    if (*strget (*s->obj))
		cfg_set (s->key, strget (*s->obj));
	} else {
	    LONG v = xget (*s->obj, setting_attr (s));
	    if (v == (s->shown < 0 ? 0 : s->shown) && find_line (config, s->key))
		continue;
	    s->shown = v;
	    if (s->kind == K_CHECK)
		cfg_set (s->key, v ? check_true (s->key) : (strncmp (s->key, "gfx_center", 10) ? "false" : "none"));
	    else if (s->kind == K_ONOFF)
		cfg_set (s->key, v ? "1" : "0");
	    else if (s->kind == K_LEVEL || s->kind == K_TENTH) {
		char num[12];
		sprintf (num, "%ld", (long) (s->kind == K_LEVEL ? 100 - v : v));
		cfg_set (s->key, num);
	    }
	    else
		cfg_set (s->key, s->vals[v]);
	}
    }
}

/***************************************************************************
 * Requesters
 */

static void message (const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start (ap, fmt);
    vsprintf (buf, fmt, ap);
    va_end (ap);
    MUI_RequestA (app, win, 0, "WarpUAE", "*_OK", "%s", (APTR) &(char *[]) { buf });
}

static LONG ask (const char *gadgets, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start (ap, fmt);
    vsprintf (buf, fmt, ap);
    va_end (ap);
    return MUI_RequestA (app, win, 0, "WarpUAE", (char *) gadgets, "%s", (APTR) &(char *[]) { buf });
}

/* File or drawer requester. path holds the initial and the chosen name. */
static int request_file (const char *title, char *path, const char *drawer, const char *pattern, int dirs)
{
    struct FileRequester *fr;
    char dir[MAXPATH], file[MAXPATH];
    char *p;
    int ok = 0;

    if (dirs) {
	strcpy (dir, path);
	file[0] = 0;
    } else {
	strcpy (dir, path);
	p = PathPart (dir);
	*p = 0;
	strcpy (file, FilePart (path));
	if (!*dir)
	    strcpy (dir, drawer);
    }

    set (app, MUIA_Application_Sleep, TRUE);
    fr = MUI_AllocAslRequestTags (ASL_FileRequest,
	ASLFR_Window,          (ULONG) xget (win, MUIA_Window_Window),
	ASLFR_TitleText,       (ULONG) title,
	ASLFR_InitialDrawer,   (ULONG) dir,
	ASLFR_InitialFile,     (ULONG) file,
	ASLFR_InitialPattern,  (ULONG) (pattern ? pattern : "#?"),
	ASLFR_DoPatterns,      !dirs && pattern,
	ASLFR_DrawersOnly,     dirs,
	ASLFR_RejectIcons,     TRUE,
	TAG_DONE);
    if (!fr) {
	set (app, MUIA_Application_Sleep, FALSE);
	message ("Cannot open a file requester.");
	return 0;
    }
    if (MUI_AslRequestTags (fr, TAG_DONE)) {
	if (strlen (fr->fr_Drawer) + strlen (fr->fr_File) + 2 < MAXPATH) {
	    strcpy (path, fr->fr_Drawer);
	    ok = dirs || (*fr->fr_File && AddPart (path, fr->fr_File, MAXPATH));
	}
    }
    MUI_FreeAslRequest (fr);
    set (app, MUIA_Application_Sleep, FALSE);
    return ok;
}

/***************************************************************************
 * Screen mode and audio mode
 */

#define SCREEN_MODE "amiga.screen_mode"	/* id,width,height,depth,overscan,autoscroll,name */
#define AHI_MODE    "ahi.mode"		/* id,mixing frequency,name or "default" */

struct Library *AHIBase;

/* The text after the n-th comma */
static const char *field (const char *s, int n)
{
    while (n-- && *s) {
	while (*s && *s++ != ',')
	    ;
    }
    return s;
}

static void show_modes (void)
{
    static char scr[MAXPATH], ahi[MAXPATH];
    const char *v = cfg_get (SCREEN_MODE, "");

    if (*v) {
	sprintf (scr, "%ld x %ld, %ld bit", (long) atol (field (v, 1)), (long) atol (field (v, 2)),
		 (long) atol (field (v, 3)));
	if (*field (v, 6))
	    sprintf (scr + strlen (scr), "  (%.80s)", field (v, 6));
    } else
	strcpy (scr, "Automatic");
    set (tx_scrmode, MUIA_Text_Contents, (ULONG) scr);
    set (st_scrsize, MUIA_Disabled, *v != 0);	/* the selected mode goes first */

    v = cfg_get (AHI_MODE, "default");
    if (strtoul (v, NULL, 0))
	sprintf (ahi, "%ld Hz  (%.80s)", (long) atol (field (v, 1)), *field (v, 2) ? field (v, 2) : v);
    else
	strcpy (ahi, "AHI preferences (unit 0)");
    set (tx_ahimode, MUIA_Text_Contents, (ULONG) ahi);
}

/* Names go into the config file, one line per option */
static void clean_name (char *s)
{
    for (; *s; s++)
	if ((UBYTE) *s < ' ')
	    *s = ' ';
}

/* cybergraphics.library, if there is a graphics card */
static struct Library *CgxBase;
#define CGX_ID_DEPTH 0x80000004UL	/* CYBRIDATTR_DEPTH */

static ULONG cgx_is_mode (ULONG id)
{
    register ULONG res __asm ("d0") = id;
    register struct Library *base __asm ("a6") = CgxBase;
    __asm__ __volatile__ ("jsr a6@(-54:W)" : "+r" (res) : "r" (base) : "d1", "a0", "a1", "cc", "memory");
    return (UWORD) res;		/* a BOOL */
}

static ULONG cgx_mode_attr (ULONG attr, ULONG id)
{
    register ULONG res __asm ("d0") = attr;
    register ULONG d1 __asm ("d1") = id;
    register struct Library *base __asm ("a6") = CgxBase;
    __asm__ __volatile__ ("jsr a6@(-102:W)" : "+r" (res), "+r" (d1) : "r" (base) : "a0", "a1", "cc", "memory");
    return res;
}

/* With a graphics card only its true colour modes are of use for E-UAE.
 * ASLSM_MinDepth alone does not hide the others everywhere. */
static ULONG screen_filter (struct Hook *hook __asm ("a0"), APTR req __asm ("a2"), ULONG id __asm ("a1"))
{
    return cgx_is_mode (id) && cgx_mode_attr (CGX_ID_DEPTH, id) > 8;
}

static struct Hook screen_filter_hook = { { NULL, NULL }, (APTR) screen_filter };

static void select_screen_mode (void)
{
    struct ScreenModeRequester *sr;
    const char *v = cfg_get (SCREEN_MODE, "");
    ULONG id;
    LONG w = 800, h = 600, d = 24, min_depth = 1;

    if ((CgxBase = OpenLibrary ("cybergraphics.library", 40)))
	min_depth = 15;

    if (*v) {
	id = strtoul (v, NULL, 0);
	w  = atol (field (v, 1));
	h  = atol (field (v, 2));
	d  = atol (field (v, 3));
    } else {
	/* begin with the mode of Workbench */
	struct Screen *s = LockPubScreen (NULL);
	id = INVALID_ID;
	if (s) {
	    id = GetVPModeID (&s->ViewPort);
	    w  = s->Width;
	    h  = s->Height;
	    d  = GetBitMapAttr (s->RastPort.BitMap, BMA_DEPTH);
	    UnlockPubScreen (NULL, s);
	}
    }

    if (d < min_depth)
	d = 24;

    set (app, MUIA_Application_Sleep, TRUE);
    sr = MUI_AllocAslRequestTags (ASL_ScreenModeRequest,
	ASLSM_Window,               (ULONG) xget (win, MUIA_Window_Window),
	ASLSM_TitleText,            (ULONG) "Select the screen mode for WarpUAE",
	ASLSM_InitialDisplayID,     id,
	ASLSM_InitialDisplayWidth,  w,
	ASLSM_InitialDisplayHeight, h,
	ASLSM_InitialDisplayDepth,  d,
	ASLSM_InitialOverscanType,  *v ? atol (field (v, 4)) : OSCAN_STANDARD,
	ASLSM_InitialAutoScroll,    *v ? atol (field (v, 5)) : TRUE,
	ASLSM_MinWidth,             320,
	ASLSM_MinHeight,            200,
	ASLSM_MinDepth,             min_depth,
	CgxBase ? ASLSM_FilterFunc : TAG_IGNORE, (ULONG) &screen_filter_hook,
	ASLSM_DoWidth,              TRUE,
	ASLSM_DoHeight,             TRUE,
	ASLSM_DoDepth,              TRUE,
	ASLSM_DoOverscanType,       TRUE,
	ASLSM_DoAutoScroll,         TRUE,
	ASLSM_PropertyFlags,        0,
	ASLSM_PropertyMask,         DIPF_IS_DUALPF | DIPF_IS_PF2PRI | DIPF_IS_HAM | DIPF_IS_EXTRAHALFBRITE,
	TAG_DONE);
    if (!sr)
	message ("Cannot open a screen mode requester.");
    else if (MUI_AslRequestTags (sr, TAG_DONE)) {
	struct NameInfo ni;
	char buf[MAXPATH];

	memset (&ni, 0, sizeof ni);
	GetDisplayInfoData (NULL, (UBYTE *) &ni, sizeof ni, DTAG_NAME, sr->sm_DisplayID);
	clean_name ((char *) ni.Name);
	sprintf (buf, "0x%08lx,%ld,%ld,%ld,%ld,%ld,%.31s", (unsigned long) sr->sm_DisplayID,
		 (long) sr->sm_DisplayWidth, (long) sr->sm_DisplayHeight, (long) sr->sm_DisplayDepth,
		 (long) sr->sm_OverscanType, (long) (sr->sm_AutoScroll ? 1 : 0), (char *) ni.Name);
	cfg_set (SCREEN_MODE, buf);
	set (cy_screen, MUIA_Cycle_Active, find_val (scr_vals, "custom"));
	show_modes ();
    }
    if (sr)
	MUI_FreeAslRequest (sr);
    if (CgxBase) {
	CloseLibrary (CgxBase);
	CgxBase = NULL;
    }
    set (app, MUIA_Application_Sleep, FALSE);
}

/* E-UAE plays one stereo sound. In stereo modes without panning ("stereo", not
 * "stereo++") it would come out of one speaker only, so do not offer them. */
static ULONG ahi_filter (struct Hook *hook __asm ("a0"), APTR req __asm ("a2"), ULONG id __asm ("a1"))
{
    ULONG stereo = FALSE, panning = TRUE;

    AHI_GetAudioAttrs (id, NULL, AHIDB_Stereo, (ULONG) &stereo, AHIDB_Panning, (ULONG) &panning, TAG_DONE);
    return !stereo || panning;
}

static struct Hook ahi_filter_hook = { { NULL, NULL }, (APTR) ahi_filter };

static void select_ahi_mode (void)
{
    struct MsgPort    *port;
    struct AHIRequest *io = NULL;
    const char        *v  = cfg_get (AHI_MODE, "default");
    int                open = 0;

    set (app, MUIA_Application_Sleep, TRUE);
    if ((port = CreateMsgPort ())
     && (io = (struct AHIRequest *) CreateIORequest (port, sizeof *io))) {
	io->ahir_Version = 4;
	open = !OpenDevice (AHINAME, AHI_NO_UNIT, (struct IORequest *) io, 0);
    }
    if (open) {
	struct AHIAudioModeRequester *ar;

	AHIBase = (struct Library *) io->ahir_Std.io_Device;
	ar = AHI_AllocAudioRequest (
	    AHIR_Window,         (ULONG) xget (win, MUIA_Window_Window),
	    AHIR_PrivateIDCMP,   TRUE,	/* the window's port belongs to MUI */
	    AHIR_TitleText,      (ULONG) "Select the audio mode for WarpUAE",
	    AHIR_InitialAudioID, strtoul (v, NULL, 0),
	    AHIR_InitialMixFreq, strtoul (v, NULL, 0) ? atol (field (v, 1)) : 44100,
	    AHIR_DoMixFreq,      TRUE,
	    AHIR_DoDefaultMode,  TRUE,
	    AHIR_FilterFunc,     (ULONG) &ahi_filter_hook,
	    TAG_DONE);
	if (ar) {
	    SetIoErr (0);
	    if (AHI_AudioRequest (ar, TAG_DONE)) {
		if (ar->ahiam_AudioID == AHI_DEFAULT_ID)
		    cfg_set (AHI_MODE, "default");
		else {
		    char name[80] = "", buf[MAXPATH];

		    AHI_GetAudioAttrs (ar->ahiam_AudioID, NULL, AHIDB_BufferLen, sizeof name,
				       AHIDB_Name, (ULONG) name, TAG_DONE);
		    clean_name (name);
		    sprintf (buf, "0x%08lx,%lu,%s", (unsigned long) ar->ahiam_AudioID,
			     (unsigned long) ar->ahiam_MixFreq, name);
		    cfg_set (AHI_MODE, buf);
		}
		show_modes ();
	    } else if (IoErr () == ERROR_NO_MORE_ENTRIES)	/* anything else is Cancel */
		message ("AHI has no audio modes to choose from.");
	    AHI_FreeAudioRequest (ar);
	} else
	    message ("Cannot open the AHI requester.");
	CloseDevice ((struct IORequest *) io);
	AHIBase = NULL;
    } else
	message ("Cannot open ahi.device version 4.");
    if (io)
	DeleteIORequest ((struct IORequest *) io);
    if (port)
	DeleteMsgPort (port);
    set (app, MUIA_Application_Sleep, FALSE);
}

/***************************************************************************
 * ROMs
 */

struct RomInfo {
    char  path[MAXPATH];
    ULONG size;
    UWORD ver, rev;
    int   encrypted;
    int   extended;		/* 1 = CD32 extended ROM, 2 = Kickstart and that, 3 = CDTV extended ROM */
};

#define MAXROMS 32
static struct RomInfo roms[MAXROMS];
static int rom_count;

static int has_exec (const UBYTE *h, int size)
{
    int i;

    for (i = 0; i < size - 6; i++)
	if (!memcmp (h + i, "exec 4", 6))
	    return 1;
    return 0;
}

/* Is it the extended ROM of a CDTV? */
static int has_cdtv (BPTR f)
{
    static UBYTE b[4096 + 4];
    LONG n, i;

    Seek (f, 0, OFFSET_BEGINNING);
    memset (b, 0, 4);
    while ((n = Read (f, b + 4, 4096)) > 0) {
	for (i = 0; i < n; i++)
	    if ((b[i] | 32) == 'c' && (b[i + 1] | 32) == 'd' && (b[i + 2] | 32) == 't' && (b[i + 3] | 32) == 'v')
		return 1;
	memcpy (b, b + n, 4);
    }
    return 0;
}

static int read_rom (const char *path, struct RomInfo *r)
{
    static UBYTE h[1024];
    BPTR f = Open ((STRPTR) path, MODE_OLDFILE);
    int ok = 0;

    if (!f)
	return 0;
    memset (r, 0, sizeof *r);
    strncpy (r->path, path, MAXPATH - 1);
    if (Read (f, h, sizeof h) == sizeof h) {
	Seek (f, 0, OFFSET_END);
	r->size = Seek (f, 0, OFFSET_BEGINNING);
	if (!memcmp (h, "AMIROMTYPE1", 11)) {
	    r->encrypted = 1;
	    r->size -= 11;
	    ok = 1;
	} else if (h[0] == 0x11 && (h[1] == 0x11 || h[1] == 0x14) && h[2] == 0x4e && h[3] == 0xf9) {
	    r->ver = h[12] << 8 | h[13];
	    r->rev = h[14] << 8 | h[15];
	    ok = 1;
	    if (r->size == 262144 && h[5] >= 0xf0 && h[5] < 0xf4)
		r->extended = 3;
	} else if (r->size == 262144 && has_cdtv (f)) {
	    r->extended = 3;
	    ok = 1;
	}
	if (ok && r->size == 1048576 && !r->encrypted) {
	    r->extended = 2;
	    if (!has_exec (h, sizeof h)) {	/* the Kickstart is the other half */
		Seek (f, 524288, OFFSET_BEGINNING);
		Read (f, h, sizeof h);
		r->ver = h[12] << 8 | h[13];
		r->rev = h[14] << 8 | h[15];
	    }
	} else if (r->size == 524288 && !r->encrypted && r->ver == 40 && r->rev == 60 && !has_exec (h, sizeof h))
	    r->extended = 1;
	else if (r->size != 262144 && r->size != 524288)
	    ok = 0;
    }
    Close (f);
    return ok;
}

/* Kickstarts for the A1200, A3000 and A4000 use 68020 instructions */
static int rom_needs_020 (const struct RomInfo *r)
{
    return (r->ver == 39 && r->rev == 106)
	|| (r->ver == 40 && (r->rev == 60 || r->rev == 68 || r->rev == 70));
}

static const char *kick_name (const struct RomInfo *r)
{
    return r->ver == 33 ? "1.2" : r->ver == 34 ? "1.3" : r->ver == 36 ? "2.0"
	 : r->ver == 37 ? (r->rev >= 299 ? "2.05" : "2.04") : r->ver == 39 ? "3.0"
	 : r->ver == 40 ? "3.1" : r->ver == 45 || r->ver == 46 ? "3.1.4" : r->ver == 47 ? "3.2" : "?";
}

static char *describe_rom (const struct RomInfo *r, char *buf)
{
    if (r->encrypted)
	sprintf (buf, "encrypted ROM, %lu KB (needs rom.key)", (unsigned long) r->size / 1024);
    else if (r->extended == 3)
	sprintf (buf, "CDTV extended ROM, %lu KB", (unsigned long) r->size / 1024);
    else if (r->extended == 1)
	sprintf (buf, "CD32 extended ROM (%d.%d), %lu KB", r->ver, r->rev, (unsigned long) r->size / 1024);
    else
	sprintf (buf, "Kickstart %s (%d.%d), %lu KB%s", kick_name (r), r->ver, r->rev, (unsigned long) r->size / 1024,
		 r->extended ? ", CD32 with extended ROM" : rom_needs_020 (r) ? ", needs a 68020" : "");
    return buf;
}

static void scan_roms (void)
{
    const char *dir = strget (st_rompath);
    struct FileInfoBlock *fib = AllocDosObject (DOS_FIB, NULL);
    BPTR lock;
    char path[MAXPATH], line[MAXPATH + 80];

    rom_count = 0;
    set (li_roms, MUIA_List_Quiet, TRUE);
    DoMethod (li_roms, MUIM_List_Clear);
    if (fib && (lock = Lock ((STRPTR) dir, SHARED_LOCK))) {
	if (Examine (lock, fib))
	    while (rom_count < MAXROMS && ExNext (lock, fib)) {
		if (fib->fib_DirEntryType > 0 || fib->fib_Size < 262144 || (fib->fib_Size > 524288 + 11 && fib->fib_Size != 1048576))
		    continue;
		strncpy (path, dir, MAXPATH - 1);
		path[MAXPATH - 1] = 0;
		if (AddPart (path, fib->fib_FileName, MAXPATH) && read_rom (path, &roms[rom_count])) {
		    char d[80];
		    sprintf (line, "%s: %s", fib->fib_FileName, describe_rom (&roms[rom_count], d));
		    DoMethod (li_roms, MUIM_List_InsertSingle, line, MUIV_List_Insert_Bottom);
		    rom_count++;
		}
	    }
	UnLock (lock);
    }
    if (fib)
	FreeDosObject (DOS_FIB, fib);
    set (li_roms, MUIA_List_Quiet, FALSE);
}

static void show_rom (void)
{
    static char info[80];
    static char qs[MAXPATH + 100];
    const char *path = cfg_get ("kickstart_rom_file", "");
    struct RomInfo r;

    if (!*path)
	strcpy (info, "\0338No ROM selected");
    else if (read_rom (path, &r))
	describe_rom (&r, info);
    else
	strcpy (info, "\0338Not found or not a Kickstart ROM");
    sprintf (qs, "%s\n%s", *path ? (char *) FilePart ((STRPTR) path) : "-", info);
    set (tx_rominfo, MUIA_Text_Contents, info);
    set (tx_qsrom, MUIA_Text_Contents, qs);
    nnset (st_rom, MUIA_String_Contents, (ULONG) path);
}

static void show_ext (void)
{
    const char *path = cfg_get ("kickstart_ext_rom_file", "");
    struct RomInfo r;

    nnset (st_ext, MUIA_String_Contents, (ULONG) path);
    set (tx_extinfo, MUIA_Text_Contents, !*path ? (ULONG) "None"
	 : !read_rom (path, &r) ? (ULONG) "\0338Not found or not a ROM"
	 : r.extended == 3 ? (ULONG) "CDTV extended ROM"
	 : r.extended || r.encrypted ? (ULONG) "CD32 extended ROM" : (ULONG) "\0338This is not an extended ROM");
    set (bt_extdel, MUIA_Disabled, !*path);
}

static void show_cd (void)
{
    static char info[80];
    const char *path = cfg_get ("cdimage0", "");
    BPTR f;

    nnset (st_cd, MUIA_String_Contents, (ULONG) path);
    if (!*path)
	strcpy (info, "No disc");
    else if (!(f = Open ((STRPTR) path, MODE_OLDFILE)))
	strcpy (info, "\0338Cannot open this file");
    else {
	int n = strlen (path);
	LONG size;

	Seek (f, 0, OFFSET_END);
	size = Seek (f, 0, OFFSET_BEGINNING);
	if (n > 4 && !Stricmp ((STRPTR) path + n - 4, (STRPTR) ".cue")) {
	    static char text[4096];
	    int tracks = 0, audio = 0;
	    char *p;

	    memset (text, 0, sizeof text);
	    Read (f, text, sizeof text - 1);
	    for (p = text; (p = strstr (p, "TRACK")); p += 5)
		tracks++;
	    for (p = text; (p = strstr (p, "AUDIO")); p += 5)
		audio++;
	    sprintf (info, "%d tracks, %d of them with music", tracks, audio);
	} else
	    sprintf (info, "One data track, %ld MB", (long) size >> 20);
	Close (f);
    }
    set (tx_cdinfo, MUIA_Text_Contents, info);
    set (bt_cddel, MUIA_Disabled, !*path);
}

/* Cartridges: Action Replay or HRTMon as it comes with WinUAE */
static const char *cart_kind (const char *path)
{
    UBYTE h[64];
    BPTR f = Open ((STRPTR) path, MODE_OLDFILE);
    ULONG size = 0;

    if (!f)
	return "\0338Cannot open this file";
    memset (h, 0, sizeof h);
    Read (f, h, sizeof h);
    Seek (f, 0, OFFSET_END);
    size = Seek (f, 0, OFFSET_BEGINNING);
    Close (f);
    if (!memcmp (h, "HRT!", 4) || !memcmp (h + 1, "HRT!", 4) || !memcmp (h + 4, "HRT!", 4))
	return "HRTMon";
    if (h[0] == 0x1f && h[1] == 0x8b)
	return "compressed file";
    return size == 65536 ? "Action Replay I" : size == 131072 ? "Action Replay II"
	 : size == 262144 ? "Action Replay III" : "\0338Not a known cartridge";
}

static void show_cart (void)
{
    const char *path = cfg_get ("cart_file", "");

    nnset (st_cart, MUIA_String_Contents, (ULONG) path);
    set (tx_cartinfo, MUIA_Text_Contents, *path ? (ULONG) cart_kind (path) : (ULONG) "No cartridge");
    set (bt_cartdel, MUIA_Disabled, !*path);
}

/***************************************************************************
 * Floppy drives
 */

static const char *drive_key (int n, const char *suffix)
{
    static char key[20];
    sprintf (key, "floppy%d%s", n, suffix);
    return key;
}

static LONG drive_type (int n)
{
    LONG t = find_val (typ_vals, cfg_get (drive_key (n, "type"), n < 1 ? "0" : "-1"));
    return t < 0 ? 0 : t;
}

static int file_protected (const char *name)
{
    struct FileInfoBlock *fib = AllocDosObject (DOS_FIB, NULL);
    BPTR lock;
    int prot = 0;

    if (fib) {
	if ((lock = Lock ((STRPTR) name, SHARED_LOCK))) {
	    if (Examine (lock, fib))
		prot = (fib->fib_Protection & FIBF_WRITE) != 0;
	    UnLock (lock);
	}
	FreeDosObject (DOS_FIB, fib);
    }
    return prot;
}

static void show_drive (int n)
{
    LONG type = drive_type (n);
    int on = strcmp (typ_vals[type], "-1") != 0;
    const char *file = cfg_get (drive_key (n, ""), "");
    int prot = *file ? file_protected (file) : 0;
    int i;

    for (i = 0; i < 2; i++) {
	struct Drive *d = &drv[i][n];
	if (!d->file)
	    continue;
	if (d->enable)
	    nnset (d->enable, MUIA_Selected, on);
	if (d->type)
	    nnset (d->type, MUIA_Cycle_Active, type);
	nnset (d->wprot, MUIA_Selected, prot);
	nnset (d->file, MUIA_String_Contents, (ULONG) file);
	set (d->select, MUIA_Disabled, !on);
	set (d->file,   MUIA_Disabled, !on);
	set (d->wprot,  MUIA_Disabled, !on || !*file);
	set (d->info,   MUIA_Disabled, !on || !*file);
	set (d->eject,  MUIA_Disabled, !on || !*file);
    }
}

static void disk_info (int n)
{
    const char *file = cfg_get (drive_key (n, ""), "");
    static UBYTE boot[1024], root[512];
    struct FileInfoBlock *fib = AllocDosObject (DOS_FIB, NULL);
    BPTR f = Open ((STRPTR) file, MODE_OLDFILE);
    char label[32] = "";
    const char *kind;
    ULONG size, sum = 0, i;
    int blank = 1;

    if (fib)
	FreeDosObject (DOS_FIB, fib);
    if (!f) {
	message ("Cannot open\n%s", file);
	return;
    }
    memset (boot, 0, sizeof boot);
    Read (f, boot, sizeof boot);
    Seek (f, 0, OFFSET_END);
    size = Seek (f, 0, OFFSET_BEGINNING);

    for (i = 0; i < 1024; i += 4) {
	ULONG v = *(ULONG *) (boot + i);
	if (sum + v < sum)
	    sum++;
	sum += v;
	if (i >= 12 && v)
	    blank = 0;
    }
    if (memcmp (boot, "DOS", 3))
	kind = !memcmp (boot, "UAE", 3) ? "extended ADF" : boot[0] == 0x1f && boot[1] == 0x8b ? "compressed"
	     : "no AmigaDOS boot block";
    else {
	static const char *fs[] = { "OFS", "FFS", "OFS international", "FFS international",
				    "OFS dir cache", "FFS dir cache" };
	kind = boot[3] < 6 ? fs[boot[3]] : "unknown DOS type";
	/* The root block is in the middle of the disk */
	Seek (f, size / 1024 * 512, OFFSET_BEGINNING);
	if (Read (f, root, 512) == 512 && *(ULONG *) root == 2 && root[432] <= 30) {
	    memcpy (label, root + 433, root[432]);
	    label[root[432]] = 0;
	}
    }
    Close (f);
    message ("%s\n\nSize: %lu KB\nFormat: %s\nDisk name: %s\nBoot block: %s",
	     FilePart ((STRPTR) file), size / 1024, kind, *label ? label : "-",
	     blank ? "empty" : sum == 0xffffffff ? "bootable" : "not bootable");
}

/***************************************************************************
 * Hard drives: each is one line of the configuration
 *   filesystem2=rw,DEVICE:VOLUME:PATH,PRIORITY
 *   hardfile2=rw,DEVICE:PATH,SECTORS,SURFACES,RESERVED,BLOCKSIZE,PRIORITY,FILESYSTEM
 */

struct Hd {
    int  file;			/* hardfile, not a directory */
    int  writable, pri;
    int  sectors, surfaces, reserved, blocksize;
    char dev[32], vol[32], path[MAXPATH], fs[MAXPATH];
};

static const char *hdsize_names[] = { "10 MB", "20 MB", "50 MB", "100 MB", "200 MB", "500 MB", "1000 MB", "2000 MB",
				      "4000 MB", "8000 MB", "16000 MB", NULL };

static int is_hd (const struct Line *l)
{
    return !Stricmp ((STRPTR) l->key, "filesystem2") || !Stricmp ((STRPTR) l->key, "hardfile2");
}

static void copy_part (char *to, int size, const char *from, const char *end)
{
    int n = end - from;

    if (n >= size)
	n = size - 1;
    memcpy (to, from, n);
    to[n] = 0;
}

static int parse_hd (const struct Line *l, struct Hd *h)
{
    const char *v = l->value, *e;
    int *num[5], i;

    memset (h, 0, sizeof *h);
    h->file = !Stricmp ((STRPTR) l->key, "hardfile2");
    if (!(e = strchr (v, ',')))
	return 0;
    h->writable = !Strnicmp ((STRPTR) v, "rw,", 3);
    v = e + 1;
    if (!(e = strchr (v, ':')))
	return 0;
    copy_part (h->dev, sizeof h->dev, v, e);
    v = e + 1;
    if (!h->file) {
	if (!(e = strchr (v, ':')))
	    return 0;
	copy_part (h->vol, sizeof h->vol, v, e);
	v = e + 1;
    }
    e = strchr (v, ',');
    if (!e)
	e = v + strlen (v);
    copy_part (h->path, sizeof h->path, v, e);
    num[0] = &h->sectors;
    num[1] = &h->surfaces;
    num[2] = &h->reserved;
    num[3] = &h->blocksize;
    num[4] = &h->pri;
    for (i = h->file ? 0 : 4; i < 5 && *e; i++) {
	*num[i] = atoi (e + 1);
	if (!(e = strchr (e + 1, ',')))
	    e = "";
    }
    if (h->file && *e)
	strncpy (h->fs, e + 1, sizeof h->fs - 1);
    return 1;
}

static void format_hd (const struct Hd *h, char *buf)
{
    if (h->file)
	sprintf (buf, "%s,%s:%s,%d,%d,%d,%d,%d,%s", h->writable ? "rw" : "ro", h->dev, h->path,
		 h->sectors, h->surfaces, h->reserved, h->blocksize, h->pri, h->fs);
    else
	sprintf (buf, "%s,%s:%s:%s,%d", h->writable ? "rw" : "ro", h->dev, h->vol, h->path, h->pri);
}

static struct Line *nth_hd (struct Line *l, int n)
{
    for (; l; l = l->next)
	if (is_hd (l) && !n--)
	    break;
    return l;
}

static int hd_changed (void)
{
    struct Line *a, *b;
    int i;

    for (i = 0; ; i++) {
	a = nth_hd (config, i);
	b = nth_hd (running, i);
	if (!a || !b)
	    return a != b;
	if (Stricmp ((STRPTR) a->key, (STRPTR) b->key) || strcmp (a->value, b->value))
	    return 1;
    }
}

/* The list only holds "key=value" */
static LONG hd_display (struct Hook *hook __asm ("a0"), char **columns __asm ("a2"), char *entry __asm ("a1"))
{
    static struct Hd h;
    static char pri[12], key[12], dev[40], line[2 * MAXPATH + 100];
    struct Line l;
    char *v;

    if (!entry) {
	columns[0] = "\33bDevice";
	columns[1] = "\33bVolume";
	columns[2] = "\33bPath";
	columns[3] = "\33bR/W";
	columns[4] = "\33bPri";
	return 0;
    }
    strncpy (line, entry, sizeof line - 1);
    columns[0] = columns[1] = columns[3] = columns[4] = "";
    columns[2] = entry;
    if (!(v = strchr (line, '=')) || v - line >= (int) sizeof key)
	return 0;
    copy_part (key, sizeof key, line, v);
    l.key   = key;
    l.value = v + 1;
    if (!parse_hd (&l, &h))
	return 0;
    sprintf (dev, "%s:", h.dev);
    sprintf (pri, "%d", h.pri);
    columns[0] = dev;
    columns[1] = h.file ? (h.sectors ? "(partition)" : "(RDB disk)") : h.vol;
    columns[2] = h.path;
    columns[3] = h.writable ? "yes" : "no";
    columns[4] = pri;
    return 0;
}

static struct Hook hd_display_hook = { { NULL, NULL }, (APTR) hd_display };

static void set_num (Object *o, int v)
{
    char buf[12];
    sprintf (buf, "%d", v);
    nnset (o, MUIA_String_Contents, (ULONG) buf);
}

/* Shows the drive which is selected in the list */
static void show_hd (void)
{
    struct Line *l = nth_hd (config, xget (li_hd, MUIA_List_Active));
    struct Hd h;

    if (xget (li_hd, MUIA_List_Active) < 0)
	l = NULL;
    memset (&h, 0, sizeof h);
    if (l && !parse_hd (l, &h))
	l = NULL;
    set (gr_hd,    MUIA_Disabled, !l);
    set (bt_hddel, MUIA_Disabled, !l);
    if (l) {
	set (st_hdvol, MUIA_Disabled, h.file);
	set (st_hdsec,  MUIA_Disabled, !h.file);
	set (st_hdsurf, MUIA_Disabled, !h.file);
	set (st_hdres,  MUIA_Disabled, !h.file);
	set (st_hdblk,  MUIA_Disabled, !h.file);
    }
    nnset (st_hdpath,  MUIA_String_Contents, (ULONG) h.path);
    nnset (st_hddev,   MUIA_String_Contents, (ULONG) h.dev);
    nnset (st_hdvol,   MUIA_String_Contents, (ULONG) h.vol);
    nnset (ck_hdwrite, MUIA_Selected, h.writable);
    set_num (st_hdpri,  h.pri);
    set_num (st_hdsec,  h.sectors);
    set_num (st_hdsurf, h.surfaces);
    set_num (st_hdres,  h.reserved);
    set_num (st_hdblk,  h.blocksize);
}

static char *hd_entry (const struct Line *l)
{
    static char buf[2 * MAXPATH + 100];

    sprintf (buf, "%s=%.*s", l->key, (int) sizeof buf - 20, l->value);
    return buf;
}

static void list_hds (LONG active)
{
    struct Line *l;
    int i;

    if (!HAVE_AUTOCONFIG)
	return;
    set (li_hd, MUIA_List_Quiet, TRUE);
    DoMethod (li_hd, MUIM_List_Clear);
    for (i = 0; (l = nth_hd (config, i)); i++)
	DoMethod (li_hd, MUIM_List_InsertSingle, hd_entry (l), MUIV_List_Insert_Bottom);
    set (li_hd, MUIA_List_Quiet, FALSE);
    if (active >= i)
	active = i - 1;
    nnset (li_hd, MUIA_List_Active, active < 0 ? MUIV_List_Active_Off : active);
    show_hd ();
}

/* No characters which mean something in the line */
static void copy_clean (char *to, int size, const char *from, const char *bad)
{
    int n = 0;

    for (; *from && n < size - 1; from++)
	if (!strchr (bad, *from))
	    to[n++] = *from;
    to[n] = 0;
}

/* One of the gadgets has changed */
static void edit_hd (void)
{
    LONG n = xget (li_hd, MUIA_List_Active);
    struct Line *l = n < 0 ? NULL : nth_hd (config, n);
    char buf[2 * MAXPATH + 100], *v;
    struct Hd h;

    if (!l || !parse_hd (l, &h))
	return;
    copy_clean (h.path, sizeof h.path, strget (st_hdpath), ",");
    copy_clean (h.dev,  sizeof h.dev,  strget (st_hddev),  ":,/");
    if (!h.file)
	copy_clean (h.vol, sizeof h.vol, strget (st_hdvol), ":,/");
    h.writable = xget (ck_hdwrite, MUIA_Selected);
    h.pri      = atoi (strget (st_hdpri));
    if (h.file) {
	h.sectors   = atoi (strget (st_hdsec));
	h.surfaces  = atoi (strget (st_hdsurf));
	h.reserved  = atoi (strget (st_hdres));
	h.blocksize = atoi (strget (st_hdblk));
    }
    format_hd (&h, buf);
    if (!strcmp (buf, l->value) || !(v = dupstr (buf)))
	return;
    free (l->value);
    l->value = v;
    set (li_hd, MUIA_List_Quiet, TRUE);
    DoMethod (li_hd, MUIM_List_InsertSingle, hd_entry (l), n);
    DoMethod (li_hd, MUIM_List_Remove, n + 1);
    nnset (li_hd, MUIA_List_Active, n);
    set (li_hd, MUIA_List_Quiet, FALSE);
}

/* The full name with the volume, the emulator may have another current drawer.
 * Returns 0 if it does not exist or cannot be used. */
static int full_path (char *path)
{
    BPTR lock = Lock (path, SHARED_LOCK);
    int ok;

    if (!lock) {
	message ("Cannot find\n%s", path);
	return 0;
    }
    ok = NameFromLock (lock, path, MAXPATH);
    UnLock (lock);
    if (ok && strchr (path, ',')) {
	message ("The name must not contain a comma:\n%s", path);
	return 0;
    }
    return ok;
}

/* A whole disk has a rigid disk block and knows its own geometry. Anything
 * else is one partition with the usual values of UAE. */
static void hd_geometry (struct Hd *h)
{
    static ULONG block[128];
    BPTR f = Open (h->path, MODE_OLDFILE);
    int i, rdb = 0;

    if (f) {
	for (i = 0; i < 16 && Read (f, block, 512) == 512; i++)
	    if (block[0] == 0x5244534b)	/* RDSK */
		rdb = 1;
	Close (f);
    }
    h->sectors   = rdb ? 0 : 32;
    h->surfaces  = rdb ? 0 : 1;
    h->reserved  = rdb ? 0 : 2;
    h->blocksize = 512;
}

/* dos.library knows files up to 2 GB: larger ones are x.hdf, x.hdf.001 ... */
#define PART_MB 2000

static int create_hdf_part (const char *path, LONG megabytes)
{
    static ULONG block[2048];
    LONG error;
    BPTR f;
    int i, ok;

    if (!(f = Open ((STRPTR) path, MODE_NEWFILE))) {
	message ("Cannot create\n%s", path);
	return 0;
    }
    /* No remains of old data where file systems are looked for */
    ok = SetFileSize (f, megabytes << 20, OFFSET_BEGINNING) != -1
	 && Seek (f, 0, OFFSET_BEGINNING) != -1;
    for (i = 0; ok && i < 16; i++)
	ok = Write (f, block, sizeof block) == sizeof block;
    error = ok ? 0 : IoErr ();
    if (!Close (f) && ok) {
	error = IoErr ();
	ok = 0;
    }
    if (!ok) {
	DeleteFile ((STRPTR) path);
	message (error == ERROR_DISK_FULL ? "Not enough space for\n%s" : "Cannot create a file of this size\n%s\n(DOS error %ld)",
		 path, error);
    }
    return ok;
}

static int create_hdf (const char *path, LONG megabytes)
{
    static char part[MAXPATH + 8];
    BPTR lock;
    int i, n;

    if ((lock = Lock ((STRPTR) path, SHARED_LOCK))) {
	UnLock (lock);
	if (!ask ("_Replace|_Cancel", "%s\nexists already. All its data will be lost!", path))
	    return 0;
    }
    /* Parts of an older one would be taken for parts of this one */
    for (i = 1; i < 256; i++) {
	sprintf (part, "%s.%03d", path, i);
	if (!(lock = Lock ((STRPTR) part, SHARED_LOCK)))
	    break;
	UnLock (lock);
	if (i == 1 && !ask ("_Delete|_Cancel", "%s\nand its continuations belong to an older hardfile\nand have to be deleted.", part))
	    return 0;
	if (!DeleteFile ((STRPTR) part)) {
	    message ("Cannot delete\n%s", part);
	    return 0;
	}
    }
    for (n = 0; megabytes > 0; n++, megabytes -= PART_MB) {
	if (n)
	    sprintf (part, "%s.%03d", path, n);
	else
	    strcpy (part, path);
	if (!create_hdf_part (part, megabytes < PART_MB ? megabytes : PART_MB)) {
	    while (n-- > 0) {
		if (n)
		    sprintf (part, "%s.%03d", path, n);
		else
		    strcpy (part, path);
		DeleteFile ((STRPTR) part);
	    }
	    return 0;
	}
    }
    return 1;
}

static void select_hd_path (char *path)
{
    const struct Line *l;
    struct Hd h;
    int i;

    /* Start where the last one was */
    path[0] = 0;
    for (i = 0; (l = nth_hd (config, i)); i++)
	if (parse_hd (l, &h))
	    strcpy (path, h.path);
    *PathPart (path) = 0;
}

/* what: 0 directory, 1 hardfile, 2 new hardfile */
static void add_hd (int what)
{
    char buf[2 * MAXPATH + 100], *p;
    const struct Line *l;
    struct Hd h, other;
    int i, n, count;

    memset (&h, 0, sizeof h);
    select_hd_path (h.path);
    if (!*h.path)
	strcpy (h.path, "PROGDIR:");
    if (!request_file (what == 0 ? "Select a directory or volume" : what == 1 ? "Select a hardfile"
		       : "Name of the new hardfile", h.path, "PROGDIR:", what ? "#?.(hdf|img|hda|raw)" : NULL, !what))
	return;
    if (what == 2) {
	if (!strchr ((char *) FilePart (h.path), '.') && strlen (h.path) < MAXPATH - 5)
	    strcat (h.path, ".hdf");
	if (!create_hdf (h.path, atoi (hdsize_names[xget (cy_hdsize, MUIA_Cycle_Active)])))
	    return;
    }
    if (!full_path (h.path))
	return;

    h.file     = what != 0;
    h.writable = !(what && file_protected (h.path));
    if (h.file)
	hd_geometry (&h);
    else {
	copy_clean (h.vol, sizeof h.vol, (char *) FilePart (h.path), ":,/");
	if (!*h.vol) {		/* a whole volume */
	    if ((p = strchr (h.path, ':'))) {
		*p = 0;
		copy_clean (h.vol, sizeof h.vol, h.path, ":,/");
		*p = ':';
	    }
	}
    }
    /* The first free name */
    for (n = 0; ; n++) {
	sprintf (h.dev, "DH%d", n);
	for (i = 0; (l = nth_hd (config, i)); i++)
	    if (parse_hd (l, &other) && !Stricmp (other.dev, h.dev))
		break;
	if (!l)
	    break;
    }
    for (count = 0; nth_hd (config, count); count++)
	;
    h.pri = count ? -count : 0;
    format_hd (&h, buf);
    add_line (&config, h.file ? "hardfile2" : "filesystem2", buf);
    list_hds (count);
    if (what == 2)
	message ("The new hardfile is empty. It appears as %s: and has to be\n"
		 "formatted on the emulated Amiga, for example with\n\n"
		 "Format DRIVE %s: NAME Work FFS QUICK%s", h.dev, h.dev,
		 atoi (hdsize_names[xget (cy_hdsize, MUIA_Cycle_Active)]) <= 4000 ? ""
		 : "\n\nThe FFS of Kickstart 3.1 only works up to 4 GB. Use a newer one\n"
		   "or PFS3 for this disk.");
}

static void remove_hd (void)
{
    LONG n = xget (li_hd, MUIA_List_Active);
    struct Line *l = n < 0 ? NULL : nth_hd (config, n), **p;

    if (!l)
	return;
    for (p = &config; *p != l; p = &(*p)->next)
	;
    *p = l->next;
    free (l->key);
    free (l->value);
    free (l);
    list_hds (n);
}

static void change_hd_path (void)
{
    char path[MAXPATH];
    LONG n = xget (li_hd, MUIA_List_Active);
    struct Line *l = n < 0 ? NULL : nth_hd (config, n);
    struct Hd h;

    if (!l || !parse_hd (l, &h))
	return;
    strcpy (path, h.path);
    if (request_file (h.file ? "Select a hardfile" : "Select a directory or volume", path, "PROGDIR:",
		      h.file ? "#?.(hdf|img|hda|raw)" : NULL, !h.file) && full_path (path)) {
	if (h.file) {
	    strcpy (h.path, path);
	    hd_geometry (&h);
	    set_num (st_hdsec,  h.sectors);
	    set_num (st_hdsurf, h.surfaces);
	    set_num (st_hdres,  h.reserved);
	    set_num (st_hdblk,  h.blocksize);
	}
	set (st_hdpath, MUIA_String_Contents, (ULONG) path);
    }
}

/***************************************************************************
 * Talking to E-UAE
 */

static void show_swapper (LONG active);
static void maps_from_config (void);

#define GUI_PORTNAME "WarpUAE GUI"	/* only to be found by a second GUI */

static struct MsgPort     *reply_port;
/* Allocated, because E-UAE may still look at it when it missed our !detach */
static struct UaeGuiStatus *status;
static BYTE                status_sig = -1;
static int                 uae_running;

/* What gm_Status was when the last message came back */
static struct UaeGuiStatus *replied_status;

/* Returns 0 if E-UAE is not there or does not answer */
static int send_command (const char *cmd)
{
    struct UaeGuiMsg *msg = AllocVec (sizeof *msg + UAEGUI_MAXCMD, MEMF_PUBLIC | MEMF_CLEAR);
    struct MsgPort *port;
    int tries;

    if (!msg)
	return 0;
    msg->gm_Msg.mn_Node.ln_Type = NT_MESSAGE;
    msg->gm_Msg.mn_Length       = sizeof *msg;
    msg->gm_Msg.mn_ReplyPort    = reply_port;
    msg->gm_Command             = (char *) (msg + 1);
    msg->gm_Status              = status;
    strncpy (msg->gm_Command, cmd, UAEGUI_MAXCMD - 1);

    Forbid ();
    if ((port = FindPort (UAE_PORTNAME)))
	PutMsg (port, (struct Message *) msg);
    Permit ();
    if (!port) {
	FreeVec (msg);
	return 0;
    }
    /* E-UAE looks at its port once per frame. If it does not answer, take the
     * message back: nothing may be on its way when our port is deleted. */
    for (tries = 0; ; tries++) {
	struct Message *m;

	if ((m = GetMsg (reply_port))) {
	    replied_status = ((struct UaeGuiMsg *) m)->gm_Status;
	    FreeVec (m);
	    return 1;
	}
	if (tries >= 250) {
	    int found = 0;

	    Forbid ();
	    if ((port = FindPort (UAE_PORTNAME))) {
		struct Node *n;
		for (n = port->mp_MsgList.lh_Head; n->ln_Succ; n = n->ln_Succ)
		    if (n == (struct Node *) msg) {
			Remove (n);
			found = 1;
			break;
		    }
	    }
	    Permit ();
	    if (found) {
		FreeVec (msg);
		return 0;
	    }
	    /* else it is being worked on, the reply comes soon */
	}
	Delay (1);
    }
}

static void drain_replies (void)
{
    struct Message *m;
    while ((m = GetMsg (reply_port)))
	FreeVec (m);
}

static void send_line (const char *key, const char *value)
{
    char buf[UAEGUI_MAXCMD];
    if (strlen (key) + strlen (value) + 2 > sizeof buf)
	return;
    sprintf (buf, "%s=%s", key, value);
    send_command (buf);
    set_line (&running, key, value);
}

static void update_buttons (void)
{
    set (bt_reset, MUIA_Disabled, !uae_running);
    set (bt_freeze, MUIA_Disabled, !uae_running);
    set (bt_stsave, MUIA_Disabled, !uae_running);
    set (bt_shot, MUIA_Disabled, !uae_running);
    set (bt_start, MUIA_Text_Contents, uae_running ? "\33cOK" : "\33cStart");
}

/* The user is done: E-UAE may have been paused for us */
static void hide_window (void)
{
    set (app, MUIA_Application_Iconified, TRUE);
    if (uae_running)
	send_command ("!resume");
}

static void show_window (void)
{
    struct Screen *scr;

    set (app, MUIA_Application_Iconified, FALSE);
    set (win, MUIA_Window_Open, TRUE);
    if (!xget (win, MUIA_Window_Open))
	return;
    if ((scr = (struct Screen *) xget (win, MUIA_Window_Screen)))
	ScreenToFront (scr);
    DoMethod (win, MUIM_Window_ToFront);
    set (win, MUIA_Window_Activate, TRUE);
}

static void detach (void)
{
    struct MsgPort *port;

    if (send_command ("!detach"))
	return;
    /* E-UAE keeps the pointer: make its signals harmless, never free status */
    Forbid ();
    status->us_SigMask = 0;
    if ((port = FindPort (UAE_PORTNAME)))
	status->us_Task = port->mp_SigTask;
    Permit ();
    status = NULL;
}

static int attach (void)
{
    status->us_Request = UGR_NONE;
    status->us_Task    = FindTask (NULL);
    status->us_SigMask = 1UL << status_sig;
    uae_running = send_command ("!attach");
    update_buttons ();
    return uae_running;
}

/***************************************************************************
 * Whole configuration
 */

/* Older versions had an own driver for USB pads. Now the USB stack has them in port 1. */
static void old_usb_pads (void)
{
    struct Line **p = &config, *l;
    int i;

    for (i = 0; i < 2; i++) {
	static const char *const keys[2] = { "joyport0", "joyport1" };
	const char *v = cfg_get (keys[i], "");

	if (!strncmp (v, "joy", 3) && v[3] >= '2')
	    cfg_set (keys[i], "joy1");
    }
    while ((l = *p))
	if (!strcmp (l->key, "amiga.usb_buttons")) {
	    *p = l->next;
	    free (l->key);
	    free (l->value);
	    free (l);
	} else
	    p = &l->next;
}

static void config_to_gui (void)
{
    int i;

    old_usb_pads ();

    settings_to_gui ();
    show_modes ();
    for (i = 0; i < 4; i++)
	show_drive (i);
    for (i = 0; i < 2; i++)
	nnset (ck_ntsc[i], MUIA_Selected, is_true (cfg_get ("ntsc", "false")));
    nnset (st_confdesc, MUIA_String_Contents, (ULONG) cfg_get ("config_description", ""));
    show_ext ();
    show_cd ();
    show_rom ();
    show_cart ();
    show_swapper (0);
    maps_from_config ();
    list_hds (0);
}

static void gui_to_config (void)
{
    int i;

    gui_to_settings ();
    /* one switch for all drives */
    for (i = 1; i < 4; i++)
	cfg_set (drive_key (i, "sound"), cfg_get ("floppy0sound", "0"));
    cfg_set ("config_description", strget (st_confdesc));
    cfg_set ("use_gui", "no");
    for (i = 0; i < 4; i++)
	cfg_set (drive_key (i, "type"), typ_vals[drive_type (i)]);
}

/* Leaves a trace of how far the program came when it ends */
static void step (const char *text)
{
    BPTR f = Open (LOG_FILE, MODE_READWRITE);

    if (f) {
	Seek (f, 0, OFFSET_END);
	FPuts (f, (STRPTR) text);
	FPuts (f, "\n");
	Close (f);
    }
}

static void save_prefs (void)
{
    set_line (&prefs, "rom_path",    strget (st_rompath));
    set_line (&prefs, "floppy_path", strget (st_floppypath));
    set_line (&prefs, "config_path", strget (st_confpath));
    set_line (&prefs, "uae",         strget (st_uae));
    set_line (&prefs, "quickstart",  xget (ck_quickstart, MUIA_Selected) ? "true" : "false");
    save_lines (prefs, PREFS_FILE);
}

/***************************************************************************
 * Quickstart
 */

struct QsConf {
    const char *name, *cpu, *chipset, *chip, *slow;
    UWORD ver, rev_min, rev_max;
};

static const struct QsConf a500[] = {
    { "1.3 ROM, OCS, 512 KB Chip + 512 KB Slow", "68000", "ocs",       "1", "2", 34, 0, 999 },
    { "1.3 ROM, ECS Agnus, 512 KB Chip + 512 KB Slow",         "68000", "ecs_agnus", "1", "2", 34, 0, 999 },
    { "1.3 ROM, ECS Agnus, 1 MB Chip",                         "68000", "ecs_agnus", "2", "0", 34, 0, 999 },
    { "1.3 ROM, OCS, 512 KB Chip",                             "68000", "ocs",       "1", "0", 34, 0, 999 },
    { "1.2 ROM, OCS, 512 KB Chip",                             "68000", "ocs",       "1", "0", 33, 0, 999 },
    { "1.2 ROM, OCS, 512 KB Chip + 512 KB Slow",               "68000", "ocs",       "1", "2", 33, 0, 999 },
    { NULL }
};
static const struct QsConf a500p[] = {
    { "2.04 ROM, ECS, 1 MB Chip", "68000", "ecs", "2", "0", 37, 0, 298 },
    { "2.04 ROM, ECS, 2 MB Chip", "68000", "ecs", "4", "0", 37, 0, 298 },
    { NULL }
};
static const struct QsConf a600[] = {
    { "2.05 ROM, ECS, 1 MB Chip", "68000", "ecs", "2", "0", 37, 299, 999 },
    { "2.05 ROM, ECS, 2 MB Chip", "68000", "ecs", "4", "0", 37, 299, 999 },
    { "3.1 ROM, ECS, 2 MB Chip",  "68000", "ecs", "4", "0", 40, 63, 63 },
    { NULL }
};
static const struct QsConf a2000[] = {
    { "1.3 ROM, OCS, 512 KB Chip + 512 KB Slow", "68000", "ocs", "1", "2", 34, 0, 999 },
    { "2.04 ROM, ECS, 1 MB Chip",                "68000", "ecs", "2", "0", 37, 0, 298 },
    { "3.1 ROM, ECS, 1 MB Chip",                 "68000", "ecs", "2", "0", 40, 63, 63 },
    { NULL }
};
static const struct QsConf a1200[] = {
#if HAVE_AGA
    { "3.1 ROM, AGA, 2 MB Chip", "68ec020", "aga", "4", "0", 40, 68, 68 },
    { "3.0 ROM, AGA, 2 MB Chip", "68ec020", "aga", "4", "0", 39, 0, 999 },
#else
    { "3.1 ROM, 2 MB Chip (ECS, no AGA yet)", "68ec020", "ecs", "4", "0", 40, 68, 68 },
    { "3.0 ROM, 2 MB Chip (ECS, no AGA yet)", "68ec020", "ecs", "4", "0", 39, 0, 999 },
#endif
    { NULL }
};

static const struct QsConf cd32[] = {
    { "3.1 ROM + extended ROM, AGA, 2 MB Chip", "68ec020", "aga", "4", "0", 40, 60, 60 },
    { NULL }
};

static const struct QsConf cdtv[] = {
    { "1.3 ROM + extended ROM, ECS Agnus, 1 MB Chip", "68000", "ecs_agnus", "2", "0", 34, 0, 999 },
    { NULL }
};

static const struct QsConf *qs_models[] = { NULL, a500, a500p, a600, a1200, a2000, cd32, cdtv };
static const char *qs_model_names[] = { "As configured", "A500", "A500+", "A600", "A1200", "A2000", "CD32", "CDTV", NULL };
#define QS_MODELS 8

static Object *cy_conf[QS_MODELS];	/* one gadget per model, on pages */

static Object *make_conf_cycle (int model)
{
    static const char *names[QS_MODELS][8];
    const struct QsConf *q = qs_models[model];
    int i = 0;

    if (q)
	for (; q[i].name && i < 7; i++)
	    names[model][i] = q[i].name;
    else
	names[model][i++] = "-";
    names[model][i] = NULL;

    return cy_conf[model] = MUI_NewObject (MUIC_Cycle, MUIA_Font, MUIV_Font_Button,
	MUIA_Cycle_Entries, (ULONG) names[model], MUIA_CycleChain, TRUE,
	MUIA_Disabled, !q, TAG_DONE);
}

static void show_model (int model)
{
    nnset (cy_model, MUIA_Cycle_Active, model);
    set (gr_conf, MUIA_Group_ActivePage, model);
}

static void apply_quickstart (void)
{
    int model = xget (cy_model, MUIA_Cycle_Active);
    const struct QsConf *q = qs_models[model];
    int i;

    if (!q)
	return;
    q += xget (cy_conf[model], MUIA_Cycle_Active);

    gui_to_config ();
    cfg_set ("cpu_type",     q->cpu);
    cfg_set ("chipset",      q->chipset);
    cfg_set ("chipmem_size", q->chip);
    cfg_set ("bogomem_size", q->slow);
    cfg_set ("fastmem_size", "0");
    cfg_set ("kickstart_rom_file", "");
    cfg_set ("kickstart_ext_rom_file", "");
    scan_roms ();
    for (i = 0; i < rom_count; i++)
	if (!roms[i].encrypted && roms[i].ver == q->ver && roms[i].extended != 1 && roms[i].extended != 3
	    && roms[i].rev >= q->rev_min && roms[i].rev <= q->rev_max) {
	    cfg_set ("kickstart_rom_file", roms[i].path);
	    break;
	}
    if (q == cd32 || q == cdtv) {
	int n;

	/* The memory for savegames, and the second half of the ROM */
	cfg_set ("flash_file", q == cd32 ? "PROGDIR:cd32.nvr" : "PROGDIR:cdtv.nvr");
	for (n = 0; i < rom_count && roms[i].extended != 2 && n <= rom_count; n++)
	    if (n == rom_count)
		i = rom_count;
	    else if (roms[n].extended == (q == cd32 ? 1 : 3)) {
		cfg_set ("kickstart_ext_rom_file", roms[n].path);
		break;
	    }
    }
    config_to_gui ();
    if (i == rom_count) {
	char buf[MAXPATH + 80];
	sprintf (buf, q == cd32 ? "\0338Kickstart 40.60 and the extended ROM are not in\n%s"
		 : q == cdtv ? "\0338Kickstart 1.3 and the CDTV extended ROM are not in\n%s"
		 : "\0338There is no matching ROM in\n%s", strget (st_rompath));
	set (tx_qsrom, MUIA_Text_Contents, buf);
    }
}

static void apply_compat (void)
{
    LONG l = xget (sl_compat, MUIA_Numeric_Value);

    gui_to_config ();
    cfg_set ("cpu_cycle_exact",     l == 0 ? "true" : "false");
    cfg_set ("blitter_cycle_exact", l == 0 ? "true" : "false");
    cfg_set ("cpu_compatible",      l <= 1 ? "true" : "false");
    cfg_set ("cpu_speed",           l <= 2 ? "real" : "max");
    settings_to_gui ();
}

static void show_compat (void)
{
    nnset (sl_compat, MUIA_Numeric_Value,
	   is_true (cfg_get ("cpu_cycle_exact", "false")) ? 0
	 : is_true (cfg_get ("cpu_compatible", "false"))  ? 1
	 : !strcmp (cfg_get ("cpu_speed", "real"), "max") ? 3 : 2);
}

/***************************************************************************
 * Stored configurations
 */

/* WinUAE's extension, hidden in the list, and E-UAE's own, shown */
#define CONF_EXT  ".uae"
#define CONF_EXT2 ".uaerc"

static int has_ext (const char *name, const char *ext)
{
    size_t n = strlen (name), e = strlen (ext);

    return n > e && !Stricmp ((STRPTR) name + n - e, (STRPTR) ext);
}

static void scan_configs (void)
{
    struct FileInfoBlock *fib = AllocDosObject (DOS_FIB, NULL);
    BPTR lock;

    set (li_conf, MUIA_List_Quiet, TRUE);
    DoMethod (li_conf, MUIM_List_Clear);
    if (fib && (lock = Lock ((STRPTR) strget (st_confpath), SHARED_LOCK))) {
	if (Examine (lock, fib))
	    while (ExNext (lock, fib)) {
		char *name = (char *) fib->fib_FileName;
		if (fib->fib_DirEntryType > 0)
		    continue;
		if (has_ext (name, CONF_EXT))
		    name[strlen (name) - strlen (CONF_EXT)] = 0;
		else if (!has_ext (name, CONF_EXT2))
		    continue;
		DoMethod (li_conf, MUIM_List_InsertSingle, fib->fib_FileName, MUIV_List_Insert_Sorted);
	    }
	UnLock (lock);
    }
    if (fib)
	FreeDosObject (DOS_FIB, fib);
    set (li_conf, MUIA_List_Quiet, FALSE);
}

/* Full name of the configuration in the name gadget */
static int config_path (char *path)
{
    const char *name = strget (st_confname);

    if (!*name) {
	message ("Enter or select the name of a configuration first.");
	return 0;
    }
    if (strlen (strget (st_confpath)) + strlen (name) + 8 > MAXPATH || strpbrk (name, "/:")) {
	message ("This is not a valid name.");
	return 0;
    }
    strcpy (path, strget (st_confpath));
    AddPart (path, (STRPTR) name, MAXPATH);
    if (!has_ext (name, CONF_EXT) && !has_ext (name, CONF_EXT2))
	strcat (path, CONF_EXT);
    return 1;
}

static void load_config (const char *path)
{
    if (!load_lines (&config, path)) {
	message ("Cannot load\n%s", path);
	return;
    }
    config_to_gui ();
    show_compat ();
    show_model (0);
}

static void save_config (void)
{
    char path[MAXPATH];
    BPTR lock;

    if (!config_path (path))
	return;
    if ((lock = Lock (path, SHARED_LOCK))) {
	UnLock (lock);
	if (!ask ("_Replace|_Cancel", "%s\nexists already.", path))
	    return;
    } else if ((lock = Lock ((STRPTR) strget (st_confpath), SHARED_LOCK)))
	UnLock (lock);
    else if ((lock = CreateDir ((STRPTR) strget (st_confpath))))
	UnLock (lock);
    gui_to_config ();
    if (!save_lines (config, path))
	message ("Cannot save\n%s", path);
    scan_configs ();
}

static void delete_config (void)
{
    char path[MAXPATH];

    if (!config_path (path) || !ask ("_Delete|_Cancel", "Really delete\n%s?", path))
	return;
    if (!DeleteFile (path))
	message ("Cannot delete\n%s", path);
    set (st_confname, MUIA_String_Contents, "");
    scan_configs ();
}

/***************************************************************************
 * Start, OK, Reset
 */

/* Zorro III is out of reach for a CPU with 24 address lines */
static int check_32bit (void)
{
    const char *cpu = cfg_get ("cpu_type", "68000");
    int fpu = strstr (cpu, "/68881") != NULL;

    if ((atoi (cfg_get ("gfxcard_size", "0")) == 0 && atoi (cfg_get ("z3mem_size", "0")) == 0)
	|| (strncmp (cpu, "68000", 5) && strncmp (cpu, "68010", 5) && strncmp (cpu, "68ec", 4)))
	return 1;
    switch (ask ("_Use 68020|_Remove them|_Cancel",
		 "The graphics card and Z3 Fast RAM need a 68020 or better.\n"
		 "They cannot be reached by the selected CPU.")) {
	case 0: return 0;
	case 1: cfg_set ("cpu_type", fpu ? "68020/68881" : "68020"); break;
	case 2: cfg_set ("gfxcard_size", "0"); cfg_set ("z3mem_size", "0"); break;
    }
    settings_to_gui ();
    return 1;
}

static int check_config (void)
{
    struct RomInfo r;
    const char *rom = cfg_get ("kickstart_rom_file", "");

    if (!*rom || !read_rom (rom, &r)) {
	message ("Select a Kickstart ROM first:\nHardware, ROM.");
	return 0;
    }
    if (rom_needs_020 (&r) && !strncmp (cfg_get ("cpu_type", "68000"), "680", 3)
	&& cfg_get ("cpu_type", "68000")[3] < '2') {
	switch (ask ("_Use 68EC020|_Start anyway|_Cancel",
		     "This is a Kickstart for the A1200, A3000 or A4000.\n"
		     "It does not run on the selected CPU.")) {
	    case 0: return 0;
	    case 1: cfg_set ("cpu_type", "68ec020"); settings_to_gui (); break;
	}
    }
    return check_32bit ();
}

/* PROGDIR: is a different place for an emulator in another drawer */
static void expand_progdir (void)
{
    struct Line *l;
    char path[MAXPATH];

    if (!Strnicmp ((STRPTR) strget (st_uae), "PROGDIR:", 8))
	return;
    for (l = config; l; l = l->next)
	if (!Strnicmp (l->value, "PROGDIR:", 8)
	 && NameFromLock (GetProgramDir (), path, MAXPATH)
	 && AddPart (path, l->value + 8, MAXPATH)) {
	    char *v = dupstr (path);
	    if (v) {
		free (l->value);
		l->value = v;
	    }
	}
}

/* state: a saved state to begin with, or NULL */
static void start_uae (const char *state)
{
    static char cmd[3 * MAXPATH + 80];
    const char *uae = strget (st_uae);
    BPTR lock, in, out;
    int i;

    gui_to_config ();
    if (!check_config ())
	return;
    if (!(lock = Lock ((STRPTR) uae, SHARED_LOCK))) {
	message ("Cannot find the emulator\n%s\nSet it on the Paths page.", uae);
	return;
    }
    if (!NameFromLock (lock, cmd + 1, MAXPATH)) {
	UnLock (lock);
	return;
    }
    UnLock (lock);
    cmd[0] = '"';
    expand_progdir ();
    if (!save_lines (config, DEFAULT_CONFIG)) {
	message ("Cannot save " DEFAULT_CONFIG);
	return;
    }
    save_prefs ();
    strcat (cmd, "\" -f \"");
    if ((lock = Lock (DEFAULT_CONFIG, SHARED_LOCK))) {
	NameFromLock (lock, cmd + strlen (cmd), sizeof cmd - strlen (cmd) - 2);
	UnLock (lock);
    }
    strcat (cmd, "\"");
    if (state) {
	strcat (cmd, " -s \"statefile=");
	strcat (cmd, state);
	strcat (cmd, "\"");
    }

    in  = Open ("NIL:", MODE_OLDFILE);
    out = Open ("NIL:", MODE_NEWFILE);
    if (SystemTags (cmd, SYS_Input, in, SYS_Output, out, SYS_Asynch, TRUE,
		    NP_StackSize, 65536, NP_WindowPtr, 0, NP_Name, (ULONG) "WarpUAE", TAG_DONE) == -1) {
	Close (in);
	Close (out);
	message ("Cannot start\n%s", uae);
	return;
    }

    set (app, MUIA_Application_Sleep, TRUE);
    for (i = 0; i < 100 && !FindPort (UAE_PORTNAME); i++)
	Delay (10);
    copy_lines (&running, config);
    i = attach ();
    set (app, MUIA_Application_Sleep, FALSE);
    if (i)
	set (app, MUIA_Application_Iconified, TRUE);
    else
	message ("WarpUAE did not start. See uae.log in its drawer.");
}

/* Pass all changes on to the running emulator */
static void apply_changes (void)
{
    struct Setting *s;
    struct Line *l, *n;
    int reset = 0;

    gui_to_config ();
    if (!check_32bit ())
	return;
    save_lines (config, DEFAULT_CONFIG);
    save_prefs ();
    if (hd_changed ()) {
	struct Line **p = &running;

	send_command ("!hdclear");
	while (*p) {
	    if (is_hd (*p)) {
		l  = *p;
		*p = l->next;
		free (l->key);
		free (l->value);
		free (l);
	    } else
		p = &(*p)->next;
	}
	for (l = config; l; l = l->next)
	    if (is_hd (l)) {
		char buf[UAEGUI_MAXCMD];
		if (strlen (l->key) + strlen (l->value) + 2 > sizeof buf)
		    continue;
		sprintf (buf, "%s=%s", l->key, l->value);
		send_command (buf);
		add_line (&running, l->key, l->value);
	    }
	reset = 1;
    }
    for (l = config; l; l = l->next) {
	if (is_hd (l))
	    continue;
	if ((n = find_line (running, l->key)) && !strcmp (n->value, l->value))
	    continue;
	if (!strncmp (l->key, "kickstart_", 10) || !strcmp (l->key, "cart_file"))
	    reset = 1;
	for (s = settings; s->key; s++)
	    if (!Stricmp ((STRPTR) s->key, (STRPTR) l->key)) {
		if (s->reset == 1)
		    reset = 1;
	    }
	send_line (l->key, l->value);
    }
    if (reset && ask ("_Reset|_Later", "Some changes need a reset of the emulated Amiga.\nReset it now?"))
	send_command ("!hardreset");
    hide_window ();
}

/***************************************************************************
 * Saved states
 */

/* The name for the emulator: it may have another current drawer. The file need
 * not exist, but its drawer has to. */
static int full_name (char *path)
{
    char file[MAXPATH];
    BPTR lock;
    int ok;

    strcpy (file, (char *) FilePart ((STRPTR) path));
    *PathPart ((STRPTR) path) = 0;
    if (!(lock = Lock ((STRPTR) path, SHARED_LOCK))) {
	message ("Cannot find the drawer\n%s", path);
	return 0;
    }
    ok = NameFromLock (lock, (STRPTR) path, MAXPATH) && AddPart ((STRPTR) path, (STRPTR) file, MAXPATH);
    UnLock (lock);
    return ok;
}

static void saved_state (int save)
{
    static char path[MAXPATH], cmd[UAEGUI_MAXCMD];
    BPTR lock;

    strcpy (path, get_line (prefs, "state_file", ""));
    if (save && nth_hd (config, 0)
     && !ask ("_Save|_Cancel", "Hard drives are not part of a saved state. When it is loaded\n"
			       "their contents may differ from what the Amiga remembers,\n"
			       "which can damage files. Better save while nothing is written."))
	return;
    if (!request_file (save ? "Save the state as" : "Load a saved state", path, "PROGDIR:", "#?.(uss|gz)", 0))
	return;
    if (save && !strchr ((char *) FilePart (path), '.') && strlen (path) < MAXPATH - 5)
	strcat (path, ".uss");
    if (!full_name (path))
	return;
    if ((lock = Lock ((STRPTR) path, SHARED_LOCK)))
	UnLock (lock);
    if (!save && !lock) {
	message ("Cannot find\n%s", path);
	return;
    }
    if (save && lock && !ask ("_Replace|_Cancel", "%s\nexists already.", path))
	return;
    set_line (&prefs, "state_file", path);
    save_prefs ();

    if (!uae_running) {
	start_uae (path);
	return;
    }
    sprintf (cmd, "%s %s", save ? "!save" : "!load", path);
    set (app, MUIA_Application_Sleep, TRUE);
    if (!send_command (cmd))
	replied_status = NULL;
    set (app, MUIA_Application_Sleep, FALSE);
    if (!replied_status)
	message ("Cannot %s\n%s", save ? "save" : "load", path);
    else
	hide_window ();
}

static void freeze (void)
{
    if (!send_command ("!freeze") || !replied_status)
	message ("There is no cartridge, or it is active already.\n"
		 "A new one is there after OK and a reset.");
    else
	hide_window ();
}

static void help (void)
{
    message ("\33bKeys in the WarpUAE window\33n (hold Ctrl and left Alt)\n\n"
	     "U: open this window\n"
	     "F1 - F4: select an image for DF0: - DF3:\n"
	     "Shift F1 - F4: eject the disk\n"
	     "G: grab or release the mouse\n"
	     "R: reset, Shift R: hard reset\n"
	     "F: button of the cartridge (Action Replay)\n"
	     "S: window or own screen\n"
	     "P: screenshot\n"
	     "I: switch the display off or on\n"
	     "Q: quit\n\n"
	     "\33bRight Alt and Help\33n: pause and open this window\n"
	     "(goes on when this window is hidden)\n\n"
	     "A click into the window grabs the mouse.\n"
	     "WarpUAE writes its messages to uae.log.");
}

/***************************************************************************
 * Drive gadgets
 */

static void set_disk (int n, const char *file)
{
    cfg_set (drive_key (n, ""), file);
    if (uae_running)
	send_line (drive_key (n, ""), file);
    show_drive (n);
}

static void select_disk (int n)
{
    char path[MAXPATH], title[40];

    strncpy (path, cfg_get (drive_key (n, ""), ""), MAXPATH - 1);
    path[MAXPATH - 1] = 0;
    sprintf (title, "Select image file for DF%d:", n);
    if (request_file (title, path, strget (st_floppypath), "#?.(adf|adz|gz|dms|fdi|zip)", 0))
	set_disk (n, path);
}

static void drive_event (int set_no, int n, int what)
{
    struct Drive *d = &drv[set_no][n];
    const char *file = cfg_get (drive_key (n, ""), "");

    switch (what) {
	case DRV_ENABLE:
	    cfg_set (drive_key (n, "type"), xget (d->enable, MUIA_Selected) ? "0" : "-1");
	    break;
	case DRV_TYPE:
	    cfg_set (drive_key (n, "type"), typ_vals[xget (d->type, MUIA_Cycle_Active)]);
	    break;
	case DRV_SELECT:
	    select_disk (n);
	    break;
	case DRV_WPROT: {
	    struct FileInfoBlock *fib = AllocDosObject (DOS_FIB, NULL);
	    BPTR lock;
	    if (fib) {
		if ((lock = Lock ((STRPTR) file, SHARED_LOCK))) {
		    LONG ok = Examine (lock, fib);
		    UnLock (lock);
		    if (ok)
			SetProtection ((STRPTR) file, xget (d->wprot, MUIA_Selected)
				       ? fib->fib_Protection | FIBF_WRITE : fib->fib_Protection & ~FIBF_WRITE);
		}
		FreeDosObject (DOS_FIB, fib);
	    }
	    break;
	}
	case DRV_INFO:
	    disk_info (n);
	    break;
	case DRV_EJECT:
	    set_disk (n, "");
	    break;
	case DRV_FILE:
	    set_disk (n, strget (d->file));
	    break;
    }
    show_drive (n);
}

/***************************************************************************
 * The tree on the left: a list with icons
 */

static struct MUI_CustomClass *tree_class;

/* Colours of mkicons.py: transparent, black, white, grey, blue, green, red, yellow */
#define C(x) ((ULONG) (x) * 0x01010101UL)
static const ULONG icon_colors[8 * 3] = {
    C (170), C (170), C (170),  C (0),   C (0),   C (0),
    C (255), C (255), C (255),  C (150), C (150), C (150),
    C (70),  C (120), C (210),  C (50),  C (170), C (70),
    C (210), C (60),  C (50),   C (235), C (195), C (70)
};

struct TreeData {
    Object *icon[ICON_COUNT];
    APTR    image[ICON_COUNT];
};

/* only one instance of the class exists */
static struct TreeData *tree_data;

static ULONG tree_dispatcher (struct IClass *cl __asm ("a0"), Object *obj __asm ("a2"), Msg msg __asm ("a1"))
{
    struct TreeData *d;
    ULONG ret;
    int i;

    switch (msg->MethodID) {
	case MUIM_Setup:
	    if (!DoSuperMethodA (cl, obj, msg))
		return FALSE;
	    d = INST_DATA (cl, obj);
	    for (i = 0; i < ICON_COUNT; i++) {
		d->icon[i] = MUI_NewObject (MUIC_Bodychunk,
		    MUIA_FixWidth,              ICON_W,
		    MUIA_FixHeight,             ICON_H,
		    MUIA_Bitmap_Width,          ICON_W,
		    MUIA_Bitmap_Height,         ICON_H,
		    MUIA_Bitmap_SourceColors,   (ULONG) icon_colors,
		    MUIA_Bitmap_Transparent,    0,
		    MUIA_Bodychunk_Depth,       ICON_D,
		    MUIA_Bodychunk_Body,        (ULONG) icon_data[i],
		    MUIA_Bodychunk_Compression, 0,
		    MUIA_Bodychunk_Masking,     0,
		    TAG_DONE);
		d->image[i] = d->icon[i] ? (APTR) DoMethod (obj, MUIM_List_CreateImage, d->icon[i], 0) : NULL;
	    }
	    tree_data = d;
	    return TRUE;

	case MUIM_Cleanup:
	    d = INST_DATA (cl, obj);
	    tree_data = NULL;
	    for (i = 0; i < ICON_COUNT; i++) {
		if (d->image[i])
		    DoMethod (obj, MUIM_List_DeleteImage, d->image[i]);
		if (d->icon[i])
		    MUI_DisposeObject (d->icon[i]);
		d->image[i] = NULL;
		d->icon[i]  = NULL;
	    }
	    break;
    }
    ret = DoSuperMethodA (cl, obj, msg);
    return ret;
}

static LONG tree_display (struct Hook *h __asm ("a0"), char **columns __asm ("a2"), struct TreeEntry *e __asm ("a1"))
{
    static char buf[80];
    static const char *indent[] = { "", "   ", "      " };

    if (tree_data && tree_data->image[e->icon])
	sprintf (buf, "%s\33O[%08lx] %s", indent[e->level], (unsigned long) tree_data->image[e->icon], e->name);
    else
	sprintf (buf, "%s%s", indent[e->level], e->name);
    columns[0] = buf;
    return 0;
}

static struct Hook tree_display_hook = { { NULL, NULL }, (APTR) tree_display };

/***************************************************************************
 * Building the window
 */

static Object *mk_string (int maxlen)
{
    return MUI_NewObject (MUIC_String, StringFrame, MUIA_String_MaxLen, maxlen, MUIA_CycleChain, TRUE, TAG_DONE);
}

static Object *mk_button (const char *label)
{
    Object *o = MUI_MakeObject (MUIO_Button, (ULONG) label);
    if (o)
	set (o, MUIA_CycleChain, TRUE);
    return o;
}

/* 0% to 100%, in steps of 1% (max is 100) or 10% (max is 10) */
static Object *mk_percent (int max)
{
    return MUI_NewObject (MUIC_Slider, MUIA_Numeric_Min, 0, MUIA_Numeric_Max, max, MUIA_Numeric_Default, max,
			  MUIA_Numeric_Format, (ULONG) (max == 100 ? "%ld%%" : "%ld0%%"), MUIA_CycleChain, TRUE, TAG_DONE);
}

/* A button that does not grow */
static Object *mk_number (void)
{
    return MUI_NewObject (MUIC_String, StringFrame, MUIA_String_MaxLen, 6, MUIA_String_Accept, (ULONG) "-0123456789",
			  MUIA_FixWidthTxt, (ULONG) "0000", MUIA_CycleChain, TRUE, TAG_DONE);
}

static Object *mk_small (const char *label)
{
    Object *o = mk_button (label);
    if (o)
	set (o, MUIA_Weight, 0);
    return o;
}

static Object *mk_text (void)
{
    return MUI_NewObject (MUIC_Text, TextFrame, MUIA_Background, MUII_TextBack, MUIA_Text_SetMin, FALSE,
			  MUIA_Text_Contents, (ULONG) "", TAG_DONE);
}

static Object *mk_check (void)
{
    Object *o = MUI_MakeObject (MUIO_Checkmark, 0);
    if (o)
	set (o, MUIA_CycleChain, TRUE);
    return o;
}

static Object *mk_cycle (const char **entries)
{
    return MUI_NewObject (MUIC_Cycle, MUIA_Font, MUIV_Font_Button, MUIA_Cycle_Entries, (ULONG) entries,
			  MUIA_CycleChain, TRUE, TAG_DONE);
}

static Object *mk_radio (const char **entries)
{
    return MUI_NewObject (MUIC_Radio, MUIA_Radio_Entries, (ULONG) entries, MUIA_CycleChain, TRUE, TAG_DONE);
}

/* [x] label */
static Object *labelled_check (Object **check, const char *label)
{
    return HGroup,
	Child, *check = mk_check (),
	Child, LLabel1 ((ULONG) label),
	Child, HSpace (0),
	End;
}

static Object *mk_drive (int set_no, int n)
{
    struct Drive *d = &drv[set_no][n];
    static const char *names[] = { "DF0:", "DF1:", "DF2:", "DF3:" };
    Object *first;

    if (set_no == 0)
	first = labelled_check (&d->enable, names[n]);
    else
	first = HGroup,
	    Child, Label2 ((ULONG) names[n]),
	    Child, d->type = mk_cycle (typ_names),
	    End;

    return VGroup,
	Child, HGroup,
	    Child, first,
	    Child, d->select = mk_button ("Select image file"),
	    Child, HSpace (0),
	    Child, Label1 ((ULONG) "Write-protected"),
	    Child, d->wprot = mk_check (),
	    Child, d->info  = mk_small (" ? "),
	    Child, d->eject = mk_small ("Eject"),
	    End,
	Child, d->file = mk_string (MAXPATH),
	End;
}

/***************************************************************************
 * Disk swapper: a list of images for quick changes (diskimage0 to 19)
 */

#define SWAPPER 20

static const char *swap_key (int n)
{
    static char key[16];
    sprintf (key, "diskimage%d", n);
    return key;
}

static int swap_count (void)
{
    int n;
    for (n = 0; n < SWAPPER && *cfg_get (swap_key (n), ""); n++)
	;
    return n;
}

static void show_swapper (LONG active)
{
    char line[MAXPATH + 20];
    int i, n = swap_count (), d;

    set (li_swap, MUIA_List_Quiet, TRUE);
    DoMethod (li_swap, MUIM_List_Clear);
    for (i = 0; i < n; i++) {
	const char *file = cfg_get (swap_key (i), "");
	char where[8] = "";

	for (d = 0; d < 4; d++)
	    if (!Stricmp ((STRPTR) cfg_get (drive_key (d, ""), ""), (STRPTR) file)) {
		sprintf (where, "DF%d: ", d);
		break;
	    }
	sprintf (line, "%d. %s%s", i + 1, where, (char *) FilePart ((STRPTR) file));
	DoMethod (li_swap, MUIM_List_InsertSingle, line, MUIV_List_Insert_Bottom);
    }
    set (li_swap, MUIA_List_Quiet, FALSE);
    if (n)
	set (li_swap, MUIA_List_Active, active < n ? active : n - 1);
}

static void swap_add_file (const char *path)
{
    int n = swap_count (), i;

    for (i = 0; i < n; i++)
	if (!Stricmp ((STRPTR) cfg_get (swap_key (i), ""), (STRPTR) path))
	    return;
    if (n < SWAPPER)
	cfg_set (swap_key (n), path);
}

/* Several files at once */
static void swap_add (void)
{
    static char path[MAXPATH];
    struct FileRequester *fr;
    LONG i;

    set (app, MUIA_Application_Sleep, TRUE);
    fr = MUI_AllocAslRequestTags (ASL_FileRequest,
	ASLFR_Window,          (ULONG) xget (win, MUIA_Window_Window),
	ASLFR_TitleText,       (ULONG) "Select disk images (Shift for several)",
	ASLFR_InitialDrawer,   (ULONG) strget (st_floppypath),
	ASLFR_InitialPattern,  (ULONG) "#?.(adf|adz|gz|dms|fdi|zip)",
	ASLFR_DoPatterns,      TRUE,
	ASLFR_DoMultiSelect,   TRUE,
	ASLFR_RejectIcons,     TRUE,
	TAG_DONE);
    if (fr && MUI_AslRequestTags (fr, TAG_DONE)) {
	if (fr->fr_NumArgs > 0)
	    for (i = 0; i < fr->fr_NumArgs; i++) {
		if (NameFromLock (fr->fr_ArgList[i].wa_Lock, (STRPTR) path, MAXPATH)
		 && AddPart ((STRPTR) path, fr->fr_ArgList[i].wa_Name, MAXPATH))
		    swap_add_file (path);
	    }
	else if (*fr->fr_File) {
	    strncpy (path, (char *) fr->fr_Drawer, MAXPATH - 1);
	    if (AddPart ((STRPTR) path, fr->fr_File, MAXPATH))
		swap_add_file (path);
	}
    }
    if (fr)
	MUI_FreeAslRequest (fr);
    set (app, MUIA_Application_Sleep, FALSE);
    show_swapper (SWAPPER);
}

static void swap_remove (void)
{
    LONG n = xget (li_swap, MUIA_List_Active);
    int i, count = swap_count ();

    if (n < 0 || n >= count)
	return;
    for (i = n; i < count; i++) {
	char *next = dupstr (i + 1 < count ? cfg_get (swap_key (i + 1), "") : "");
	if (next)
	    cfg_set (swap_key (i), next);
	free (next);
    }
    show_swapper (n);
}

static void set_disk (int n, const char *file);

static void swap_insert (int drive)
{
    LONG n = xget (li_swap, MUIA_List_Active);

    if (n < 0 || n >= swap_count ())
	return;
    if (!strcmp (typ_vals[drive_type (drive)], "-1"))
	cfg_set (drive_key (drive, "type"), "0");
    set_disk (drive, cfg_get (swap_key (n), ""));
    show_swapper (n);
}

/* An empty disk, or one formatted like Format does it (not bootable) */
static int write_adf (const char *path, int hd, int fs, const char *name)
{
    static ULONG block[128];
    LONG blocks = hd ? 3520 : 1760, root = blocks / 2, i, j;
    BPTR f = Open ((STRPTR) path, MODE_NEWFILE);
    struct DateStamp ds;
    ULONG sum;
    int ok = 1;

    if (!f)
	return 0;
    DateStamp (&ds);
    for (i = 0; ok && i < blocks; i++) {
	memset (block, 0, sizeof block);
	if (fs && i == 0)
	    block[0] = 0x444f5300 + fs - 1;	/* DOS\0 or DOS\1 */
	if (fs && i == root) {
	    block[0]   = 2;
	    block[3]   = 72;
	    block[78]  = ~0UL;		/* the bitmap is valid */
	    block[79]  = root + 1;
	    block[105] = block[118] = block[121] = ds.ds_Days;
	    block[106] = block[119] = block[122] = ds.ds_Minute;
	    block[107] = block[120] = block[123] = ds.ds_Tick;
	    ((UBYTE *) block)[432] = strlen (name);
	    memcpy ((UBYTE *) block + 433, name, strlen (name));
	    block[127] = 1;
	    for (sum = j = 0; j < 128; j++)
		sum += block[j];
	    block[5] = -sum;
	}
	if (fs && i == root + 1) {
	    for (j = 2; j < blocks; j++)
		if (j != root && j != root + 1)
		    block[1 + (j - 2) / 32] |= 1UL << ((j - 2) & 31);
	    for (sum = j = 0; j < 128; j++)
		sum += block[j];
	    block[0] = -sum;
	}
	ok = Write (f, block, 512) == 512;
    }
    if (!Close (f))
	ok = 0;
    if (!ok)
	DeleteFile ((STRPTR) path);
    return ok;
}

static void create_disk (void)
{
    static char path[MAXPATH];
    char name[31];
    BPTR lock;
    int ok;

    copy_clean (name, sizeof name, strget (st_adfname), ":/");
    if (!*name)
	strcpy (name, "Empty");
    strncpy (path, strget (st_floppypath), MAXPATH - 40);
    AddPart ((STRPTR) path, (STRPTR) name, MAXPATH);
    strcat (path, ".adf");
    if (!request_file ("Name of the new disk image", path, strget (st_floppypath), NULL, 0))
	return;
    if ((lock = Lock ((STRPTR) path, SHARED_LOCK))) {
	UnLock (lock);
	if (!ask ("_Replace|_Cancel", "%s\nexists already. All its data will be lost!", path))
	    return;
    }
    set (app, MUIA_Application_Sleep, TRUE);
    ok = write_adf (path, xget (cy_adfsize, MUIA_Cycle_Active), xget (cy_adffs, MUIA_Cycle_Active), name);
    set (app, MUIA_Application_Sleep, FALSE);
    if (!ok || !full_path (path)) {
	if (!ok)
	    message ("Cannot create\n%s", path);
	return;
    }
    swap_add_file (path);
    show_swapper (SWAPPER);
}

static Object *page_swapper (void)
{
    static const char *sizes[] = { "3.5\" DD, 880 KB", "3.5\" HD, 1760 KB", NULL };
    static const char *formats[] = { "Unformatted", "Formatted, OFS", "Formatted, FFS", NULL };

    return VGroup,
	Child, VGroup, GroupFrameT ("Disk images (double click inserts into DF0:)"),
	    Child, lv_swap = MUI_NewObject (MUIC_Listview, MUIA_CycleChain, TRUE,
		MUIA_Listview_List, li_swap = MUI_NewObject (MUIC_List, InputListFrame,
		    MUIA_List_ConstructHook, MUIV_List_ConstructHook_String,
		    MUIA_List_DestructHook,  MUIV_List_DestructHook_String,
		    TAG_DONE),
		TAG_DONE),
	    Child, HGroup,
		Child, bt_swapadd = mk_button ("Add..."),
		Child, bt_swapdel = mk_button ("Remove"),
		Child, Label1 ((ULONG) "Insert:"),
		Child, bt_swapdf[0] = mk_small ("DF0:"),
		Child, bt_swapdf[1] = mk_small ("DF1:"),
		Child, bt_swapdf[2] = mk_small ("DF2:"),
		Child, bt_swapdf[3] = mk_small ("DF3:"),
		End,
	    End,
	Child, VGroup, GroupFrameT ("New disk"),
	    Child, HGroup,
		Child, cy_adfsize = mk_cycle (sizes),
		Child, cy_adffs = mk_cycle (formats),
		End,
	    Child, HGroup,
		Child, Label2 ((ULONG) "Name:"),
		Child, st_adfname = mk_string (31),
		Child, bt_adfnew = mk_small ("Create..."),
		End,
	    End,
	End;
}

/***************************************************************************
 * Key map: amiga.keymap=from:to,... and amiga.pad_buttons, see ami-input.c
 */

static const struct { int code; const char *name; } key_names[] = {
    { 0x00, "`" },
    { 0x01, "1" },
    { 0x02, "2" },
    { 0x03, "3" },
    { 0x04, "4" },
    { 0x05, "5" },
    { 0x06, "6" },
    { 0x07, "7" },
    { 0x08, "8" },
    { 0x09, "9" },
    { 0x0a, "0" },
    { 0x0b, "-" },
    { 0x0c, "=" },
    { 0x0d, "\\" },
    { 0x0f, "Num 0" },
    { 0x10, "Q" },
    { 0x11, "W" },
    { 0x12, "E" },
    { 0x13, "R" },
    { 0x14, "T" },
    { 0x15, "Y" },
    { 0x16, "U" },
    { 0x17, "I" },
    { 0x18, "O" },
    { 0x19, "P" },
    { 0x1a, "[" },
    { 0x1b, "]" },
    { 0x1d, "Num 1" },
    { 0x1e, "Num 2" },
    { 0x1f, "Num 3" },
    { 0x20, "A" },
    { 0x21, "S" },
    { 0x22, "D" },
    { 0x23, "F" },
    { 0x24, "G" },
    { 0x25, "H" },
    { 0x26, "J" },
    { 0x27, "K" },
    { 0x28, "L" },
    { 0x29, ";" },
    { 0x2a, "'" },
    { 0x2b, "Extra key (Return)" },
    { 0x2d, "Num 4" },
    { 0x2e, "Num 5" },
    { 0x2f, "Num 6" },
    { 0x30, "Extra key (Shift)" },
    { 0x31, "Z" },
    { 0x32, "X" },
    { 0x33, "C" },
    { 0x34, "V" },
    { 0x35, "B" },
    { 0x36, "N" },
    { 0x37, "M" },
    { 0x38, "," },
    { 0x39, "." },
    { 0x3a, "/" },
    { 0x3c, "Num ." },
    { 0x3d, "Num 7" },
    { 0x3e, "Num 8" },
    { 0x3f, "Num 9" },
    { 0x40, "Space" },
    { 0x41, "Backspace" },
    { 0x42, "Tab" },
    { 0x43, "Num Enter" },
    { 0x44, "Return" },
    { 0x45, "Esc" },
    { 0x46, "Del" },
    { 0x4a, "Num -" },
    { 0x4c, "Cursor up" },
    { 0x4d, "Cursor down" },
    { 0x4e, "Cursor right" },
    { 0x4f, "Cursor left" },
    { 0x50, "F1" },
    { 0x51, "F2" },
    { 0x52, "F3" },
    { 0x53, "F4" },
    { 0x54, "F5" },
    { 0x55, "F6" },
    { 0x56, "F7" },
    { 0x57, "F8" },
    { 0x58, "F9" },
    { 0x59, "F10" },
    { 0x5a, "Num (" },
    { 0x5b, "Num )" },
    { 0x5c, "Num /" },
    { 0x5d, "Num *" },
    { 0x5e, "Num +" },
    { 0x5f, "Help" },
    { 0x60, "Left Shift" },
    { 0x61, "Right Shift" },
    { 0x62, "Caps Lock" },
    { 0x63, "Ctrl" },
    { 0x64, "Left Alt" },
    { 0x65, "Right Alt" },
    { 0x66, "Left Amiga" },
    { 0x67, "Right Amiga" }
};
#define KEYS (sizeof key_names / sizeof key_names[0])

static const struct { const char *id, *name; } target_names[] = {
    { "up2", "Port 2: up" }, { "down2", "Port 2: down" }, { "left2", "Port 2: left" },
    { "right2", "Port 2: right" }, { "fire2", "Port 2: fire" }, { "auto2", "Port 2: autofire" },
    { "red2", "CD32 pad: red" }, { "blue2", "CD32 pad: blue" }, { "green2", "CD32 pad: green" },
    { "yellow2", "CD32 pad: yellow" }, { "play2", "CD32 pad: play" },
    { "reverse2", "CD32 pad: reverse" }, { "forward2", "CD32 pad: forward" },
    { "second2", "Port 2: 2nd button" }, { "third2", "Port 2: 3rd button" },
    { "up1", "Port 1: up" }, { "down1", "Port 1: down" }, { "left1", "Port 1: left" },
    { "right1", "Port 1: right" }, { "fire1", "Port 1: fire" }, { "auto1", "Port 1: autofire" },
    { "second1", "Port 1: 2nd button" }, { "third1", "Port 1: 3rd button" },
    { "quit", "Quit the emulator" },
    { "none", "Nothing" }
};
#define TARGETS (sizeof target_names / sizeof target_names[0])

static const char *source_names[] = { "Key", "Pad: green", "Pad: yellow", "Pad: play", "Pad: reverse", "Pad: forward", NULL };
#define PAD_BUTTONS 5

#define MAXMAP 60
static struct { int from; char to[10]; } maps[MAXMAP];	/* from: raw key or 128 + pad button */
static int map_count;
static int map_key = -1;	/* the key which was pressed */

static const char *key_name (int code)
{
    static char buf[16];
    unsigned int i;

    for (i = 0; i < KEYS; i++)
	if (key_names[i].code == code)
	    return key_names[i].name;
    sprintf (buf, "Key $%02x", code);
    return buf;
}

static const char *target_name (const char *id)
{
    unsigned int i;

    for (i = 0; i < TARGETS; i++)
	if (!Stricmp ((STRPTR) target_names[i].id, (STRPTR) id))
	    return target_names[i].name;
    return key_name (strtol (id, NULL, 16));
}

static void set_map (int from, const char *to)
{
    int i;

    for (i = 0; i < map_count && maps[i].from != from; i++)
	;
    if (i == MAXMAP)
	return;
    if (i == map_count)
	map_count++;
    maps[i].from = from;
    strncpy (maps[i].to, to, sizeof maps[i].to - 1);
}

static void show_maps (void)
{
    char line[80];
    int i;

    set (li_maps, MUIA_List_Quiet, TRUE);
    DoMethod (li_maps, MUIM_List_Clear);
    for (i = 0; i < map_count; i++) {
	sprintf (line, "%s -> ", maps[i].from < 128 ? key_name (maps[i].from) : source_names[maps[i].from - 127]);
	strcat (line, target_name (maps[i].to));
	DoMethod (li_maps, MUIM_List_InsertSingle, line, MUIV_List_Insert_Bottom);
    }
    set (li_maps, MUIA_List_Quiet, FALSE);
}

static const char *next_word (const char *s, char *word)
{
    int n = 0;

    for (; *s && *s != ','; s++)
	if (n < 9)
	    word[n++] = *s;
    word[n] = 0;
    return *s ? s + 1 : s;
}

static void maps_from_config (void)
{
    const char *s;
    char word[10], *end;
    int i;

    map_count = 0;
    memset (maps, 0, sizeof maps);
    for (s = cfg_get ("amiga.keymap", ""); *s; ) {
	long from = strtol (s, &end, 16);
	if (*end != ':' || from < 0 || from > 127)
	    break;
	s = next_word (end + 1, word);
	set_map (from, word);
    }
    for (s = cfg_get ("amiga.pad_buttons", ""), i = 0; *s && i < PAD_BUTTONS; i++) {
	s = next_word (s, word);
	if (Stricmp ((STRPTR) word, "none"))
	    set_map (128 + i, word);
    }
    show_maps ();
}

static void maps_to_config (void)
{
    static char keys[MAXMAP * 13 + 1];
    char pad[PAD_BUTTONS * 10 + 1] = "";
    int i, j;

    keys[0] = 0;
    for (i = 0; i < map_count; i++)
	if (maps[i].from < 128)
	    sprintf (keys + strlen (keys), "%s%02x:%s", *keys ? "," : "", maps[i].from, maps[i].to);
    for (j = 0; j < PAD_BUTTONS; j++) {
	for (i = 0; i < map_count && maps[i].from != 128 + j; i++)
	    ;
	sprintf (pad + strlen (pad), "%s%s", j ? "," : "", i < map_count ? maps[i].to : "none");
    }
    cfg_set ("amiga.keymap", keys);
    cfg_set ("amiga.pad_buttons", pad);
    show_maps ();
}

static void add_map (void)
{
    LONG src = xget (cy_mapsrc, MUIA_Cycle_Active), t = xget (li_targets, MUIA_List_Active);
    char id[10];

    if (src == 0 && map_key < 0) {
	message ("Click \"Press a key...\" and press the key first.");
	return;
    }
    if (t < 0) {
	message ("Select what it should do in the list on the right.");
	return;
    }
    if (t < (LONG) TARGETS)
	strcpy (id, target_names[t].id);
    else
	sprintf (id, "%02x", key_names[t - TARGETS].code);
    if (strlen (cfg_get ("amiga.keymap", "")) > 440) {
	message ("There are too many entries.");
	return;
    }
    set_map (src ? 127 + src : map_key, id);
    maps_to_config ();
}

static void remove_map (void)
{
    LONG n = xget (li_maps, MUIA_List_Active);

    if (n < 0 || n >= map_count)
	return;
    memmove (&maps[n], &maps[n + 1], (map_count - n - 1) * sizeof maps[0]);
    map_count--;
    maps_to_config ();
    set (li_maps, MUIA_List_Active, n < map_count ? n : map_count - 1);
}

/* A text which can wait for a key */
static struct MUI_CustomClass *key_class;
struct KeyData {
    struct MUI_EventHandlerNode ehn;
    int waiting;
};
#define MUIM_Key_Wait 0x80454155	/* private */

static ULONG key_dispatcher (struct IClass *cl __asm ("a0"), Object *obj __asm ("a2"), Msg msg __asm ("a1"))
{
    struct KeyData *d = INST_DATA (cl, obj);

    switch (msg->MethodID) {
	case MUIM_Setup:
	    if (!DoSuperMethodA (cl, obj, msg))
		return FALSE;
	    d->ehn.ehn_Object   = obj;
	    d->ehn.ehn_Class    = cl;
	    d->ehn.ehn_Events   = IDCMP_RAWKEY;
	    d->ehn.ehn_Priority = 5;
	    d->ehn.ehn_Flags    = 0;
	    DoMethod (_win (obj), MUIM_Window_AddEventHandler, &d->ehn);
	    return TRUE;
	case MUIM_Cleanup:
	    DoMethod (_win (obj), MUIM_Window_RemEventHandler, &d->ehn);
	    d->waiting = 0;
	    break;
	case MUIM_Key_Wait:
	    d->waiting = 1;
	    set (obj, MUIA_Text_Contents, (ULONG) "\0338Press a key now");
	    return 0;
	case MUIM_HandleEvent: {
	    struct IntuiMessage *im = ((struct MUIP_HandleEvent *) msg)->imsg;

	    if (d->waiting && im && im->Class == IDCMP_RAWKEY && im->Code < 0x68
		&& !(im->Qualifier & IEQUALIFIER_REPEAT)) {
		d->waiting = 0;
		map_key    = im->Code;
		set (obj, MUIA_Text_Contents, (ULONG) key_name (map_key));
		return MUI_EventHandlerRC_Eat;
	    }
	    return 0;
	}
    }
    return DoSuperMethodA (cl, obj, msg);
}

static Object *page_keys (void)
{
    static const char *list[TARGETS + KEYS + 1];
    unsigned int i;

    for (i = 0; i < TARGETS; i++)
	list[i] = target_names[i].name;
    for (i = 0; i < KEYS; i++)
	list[TARGETS + i] = key_names[i].name;

    return VGroup,
	Child, HGroup,
	    Child, VGroup, GroupFrameT ("Changed keys and buttons"),
		Child, lv_maps = MUI_NewObject (MUIC_Listview, MUIA_CycleChain, TRUE,
		    MUIA_Listview_List, li_maps = MUI_NewObject (MUIC_List, InputListFrame,
			MUIA_List_ConstructHook, MUIV_List_ConstructHook_String,
			MUIA_List_DestructHook,  MUIV_List_DestructHook_String,
			TAG_DONE),
		    TAG_DONE),
		Child, bt_mapdel = mk_button ("Remove"),
		End,
	    Child, VGroup, GroupFrameT ("What it should do"),
		Child, lv_targets = MUI_NewObject (MUIC_Listview, MUIA_CycleChain, TRUE,
		    MUIA_Listview_List, li_targets = MUI_NewObject (MUIC_List, InputListFrame,
			MUIA_List_SourceArray, (ULONG) list,
			TAG_DONE),
		    TAG_DONE),
		End,
	    End,
	Child, HGroup,
	    Child, cy_mapsrc = mk_cycle (source_names),
	    Child, tx_mapkey = NewObject (key_class->mcc_Class, NULL, TextFrame,
		MUIA_Background, MUII_TextBack, MUIA_Text_SetMin, FALSE,
		MUIA_Text_Contents, (ULONG) "", TAG_DONE),
	    Child, bt_mapkey = mk_small ("Press a key..."),
	    Child, bt_mapadd = mk_small ("Add"),
	    End,
	End;
}

#define PageStart VGroup, Child, VSpace (0)
#define PageEnd   Child, VSpace (0), End

static Object *page_about (void)
{
    return PageStart,
	Child, MUI_NewObject (MUIC_Text, MUIA_Text_Contents, (ULONG)
	    "\33c\33bWarpUAE " VERSION "\33n\n"
	    "Amiga emulator for WarpOS on PiStorm\n\n"
	    "Emulates OCS, ECS and AGA Amigas, CD32 and CDTV\n"
	    "with a 68000 to 68060, hard disks, Picasso96,\n"
	    "AHI sound and game pads\n\n"
	    "\33bBased on\33n\n"
	    "UAE by Bernd Schmidt\n"
	    "E-UAE by Richard Drummond\n"
	    "WinUAE by Toni Wilen\n"
	    "and the work of all their contributors\n\n"
	    "Free software, GNU General Public License 2\n"
	    "User interface: MUI by Stefan Stuntz", TAG_DONE),
	PageEnd;
}

static Object *page_paths (void)
{
    return PageStart,
	Child, ColGroup (3), GroupFrameT ("Paths"),
	    Child, Label2 ((ULONG) "System ROMs:"),
	    Child, st_rompath = mk_string (MAXPATH),
	    Child, bt_rompath = mk_small ("..."),
	    Child, Label2 ((ULONG) "Floppy images:"),
	    Child, st_floppypath = mk_string (MAXPATH),
	    Child, bt_floppypath = mk_small ("..."),
	    Child, Label2 ((ULONG) "Configuration files:"),
	    Child, st_confpath = mk_string (MAXPATH),
	    Child, bt_confpath = mk_small ("..."),
	    End,
	Child, HGroup, GroupFrameT ("Emulator"),
	    Child, Label2 ((ULONG) "WarpUAE program:"),
	    Child, st_uae = mk_string (MAXPATH),
	    Child, bt_uae = mk_small ("..."),
	    End,
	PageEnd;
}

static Object *page_quickstart (void)
{
    return PageStart,
	Child, ColGroup (2), GroupFrameT ("Emulated Hardware"),
	    Child, Label2 ((ULONG) "Model:"),
	    Child, HGroup,
		Child, cy_model = mk_cycle (qs_model_names),
		Child, ck_ntsc[0] = mk_check (),
		Child, LLabel1 ((ULONG) "NTSC"),
		End,
	    Child, Label2 ((ULONG) "Configuration:"),
	    Child, gr_conf = PageGroup,
		Child, make_conf_cycle (0),
		Child, make_conf_cycle (1),
		Child, make_conf_cycle (2),
		Child, make_conf_cycle (3),
		Child, make_conf_cycle (4),
		Child, make_conf_cycle (5),
		Child, make_conf_cycle (6),
		Child, make_conf_cycle (7),
		End,
	    Child, Label ((ULONG) "ROM:"),
	    Child, tx_qsrom = MUI_NewObject (MUIC_Text, MUIA_Text_Contents, (ULONG) "\n",
					     MUIA_Text_SetMin, FALSE, TAG_DONE),
	    End,
	Child, HGroup, GroupFrameT ("Compatibility vs Required CPU Power"),
	    Child, Label1 ((ULONG) "Best compatibility"),
	    Child, sl_compat = MUI_NewObject (MUIC_Slider, MUIA_Numeric_Min, 0, MUIA_Numeric_Max, 3,
					      MUIA_Slider_Quiet, TRUE, MUIA_CycleChain, TRUE, TAG_DONE),
	    Child, LLabel1 ((ULONG) "Low compatibility"),
	    End,
	Child, VGroup, GroupFrameT ("Emulated Drives"),
	    Child, mk_drive (0, 0),
	    Child, mk_drive (0, 1),
	    End,
	Child, HGroup,
	    Child, HSpace (0),
	    Child, HGroup, GroupFrameT ("Mode"),
		Child, labelled_check (&ck_quickstart, "Start in Quickstart mode"),
		End,
	    End,
	PageEnd;
}

static Object *page_configs (void)
{
    return VGroup,
	Child, VGroup, GroupFrameT ("Configurations"),
	    Child, lv_conf = MUI_NewObject (MUIC_Listview, MUIA_CycleChain, TRUE,
		MUIA_Listview_List, li_conf = MUI_NewObject (MUIC_List, InputListFrame,
		    MUIA_List_ConstructHook, MUIV_List_ConstructHook_String,
		    MUIA_List_DestructHook,  MUIV_List_DestructHook_String,
		    TAG_DONE),
		TAG_DONE),
	    End,
	Child, ColGroup (2),
	    Child, Label2 ((ULONG) "Name:"),
	    Child, st_confname = mk_string (108),
	    Child, Label2 ((ULONG) "Description:"),
	    Child, st_confdesc = mk_string (128),
	    End,
	Child, HGroup, MUIA_Group_SameSize, TRUE,
	    Child, bt_confload = mk_button ("Load"),
	    Child, bt_confsave = mk_button ("Save"),
	    Child, bt_confdel  = mk_button ("Delete"),
	    End,
	End;
}

static Object *page_cpu (void)
{
    return PageStart,
	Child, HGroup,
	    Child, VGroup, GroupFrameT ("CPU"),
		Child, cy_cpu = mk_cycle (cpu_names),
		Child, labelled_check (&ck_mmu, "MMU (68030+, slow)"),
		Child, VSpace (0),
		End,
	    Child, VGroup,
		Child, VGroup, GroupFrameT ("CPU Emulation Speed"),
		    Child, ra_speed = mk_radio (speed_names),
		    End,
		Child, VGroup, GroupFrameT ("Compatibility"),
		    Child, labelled_check (&ck_compat, "More compatible (68000)"),
		    Child, labelled_check (&ck_cycle, "Cycle-exact CPU / Chip RAM"),
		    Child, labelled_check (&ck_blitcycle, "Cycle-exact blitter"),
		    Child, VSpace (0),
		    End,
		End,
	    End,
	PageEnd;
}

static Object *page_chipset (void)
{
    return PageStart,
	Child, HGroup,
	    Child, VGroup, GroupFrameT ("Chipset"),
		Child, ra_chipset = mk_radio (cs_names),
		Child, VSpace (0),
		End,
	    Child, VGroup, GroupFrameT ("Options"),
		Child, labelled_check (&ck_ntsc[1], "NTSC"),
		Child, labelled_check (&ck_immblit, "Immediate blitter"),
		Child, VSpace (0),
		End,
	    End,
	Child, HGroup, GroupFrameT ("Collision Level"),
	    Child, cy_collision = mk_cycle (coll_names),
	    End,
	PageEnd;
}

static Object *page_rom (void)
{
    return VGroup,
	Child, VGroup, GroupFrameT ("System ROM Settings"),
	    Child, HGroup,
		Child, Label2 ((ULONG) "Main ROM file:"),
		Child, st_rom = mk_string (MAXPATH),
		Child, bt_rom = mk_small ("..."),
		End,
	    Child, tx_rominfo = MUI_NewObject (MUIC_Text, TextFrame, MUIA_Background, MUII_TextBack,
					       MUIA_Text_SetMin, FALSE, TAG_DONE),
	    Child, HGroup,
		Child, Label2 ((ULONG) "Extended ROM file (CD32, CDTV):"),
		Child, st_ext = mk_string (MAXPATH),
		Child, bt_ext = mk_small ("..."),
		Child, bt_extdel = mk_small ("Remove"),
		End,
	    Child, tx_extinfo = mk_text (),
	    End,
	Child, VGroup, GroupFrameT ("Found ROMs (double click to select)"),
	    Child, lv_roms = MUI_NewObject (MUIC_Listview, MUIA_CycleChain, TRUE,
		MUIA_Listview_List, li_roms = MUI_NewObject (MUIC_List, InputListFrame,
		    MUIA_List_ConstructHook, MUIV_List_ConstructHook_String,
		    MUIA_List_DestructHook,  MUIV_List_DestructHook_String,
		    TAG_DONE),
		TAG_DONE),
	    Child, HGroup,
		Child, HSpace (0),
		Child, bt_romscan = mk_small ("Rescan ROMs"),
		End,
	    End,
	Child, VGroup, GroupFrameT ("Cartridge (Action Replay, HRTMon)"),
	    Child, HGroup,
		Child, Label2 ((ULONG) "ROM file:"),
		Child, st_cart = mk_string (MAXPATH),
		Child, bt_cart = mk_small ("..."),
		Child, bt_cartdel = mk_small ("Remove"),
		End,
	    Child, HGroup,
		Child, tx_cartinfo = mk_text (),
		Child, bt_freeze = mk_small ("Freeze"),
		End,
	    End,
	End;
}

static Object *page_ram (void)
{
    return PageStart,
	Child, ColGroup (2), GroupFrameT ("Memory Settings"),
	    Child, Label1 ((ULONG) "Chip:"),
	    Child, cy_chip = mk_cycle (chip_names),
	    Child, Label1 ((ULONG) "Slow:"),
	    Child, cy_slow = mk_cycle (slow_names),
	    Child, Label1 ((ULONG) "Fast:"),
	    Child, cy_fast = mk_cycle (fast_names),
	    Child, Label1 ((ULONG) "Z3 Fast:"),
	    Child, cy_z3 = mk_cycle (z3_names),
	    Child, Label1 ((ULONG) "Graphics card:"),
	    Child, cy_rtg = mk_cycle (rtg_names),
	    End,
	HAVE_AUTOCONFIG ? TAG_IGNORE : Child, HAVE_AUTOCONFIG ? 0 : (ULONG) MUI_NewObject (MUIC_Text,
	    MUIA_Text_Contents, (ULONG) "\33cFast RAM is not supported by this build of WarpUAE.", TAG_DONE),
	HAVE_AUTOCONFIG ? Child : TAG_IGNORE, !HAVE_AUTOCONFIG ? 0 : (ULONG) MUI_NewObject (MUIC_Text,
	    MUIA_Text_Contents, (ULONG) "\33cZ3 Fast and the graphics card need a 68020 or 68040\n"
	    "(not a 68EC020). The card is for Picasso96 in the emulated\n"
	    "Amiga: install it there with the driver \"uaegfx\".", TAG_DONE),
	PageEnd;
}

static Object *page_floppy (void)
{
    return PageStart,
	Child, VGroup, GroupFrameT ("Floppy Drives"),
	    Child, mk_drive (1, 0),
	    Child, mk_drive (1, 1),
	    Child, mk_drive (1, 2),
	    Child, mk_drive (1, 3),
	    End,
	Child, HGroup, GroupFrameT ("Floppy Drive Emulation Speed"),
	    Child, cy_fspeed = mk_cycle (fsp_names),
	    End,
	Child, HGroup, GroupFrameT ("Floppy Drive Sounds"),
	    Child, HGroup, MUIA_Weight, 0,
		Child, ck_drvsound = mk_check (),
		Child, LLabel1 ((ULONG) "Enabled"),
		End,
	    Child, Label1 ((ULONG) "Volume:"),
	    Child, sl_drvvolume = mk_percent (100),
	    End,
	PageEnd;
}

static Object *page_hard (void)
{
    if (!HAVE_AUTOCONFIG)
	return PageStart,
	    Child, MUI_NewObject (MUIC_Text, MUIA_Text_Contents, (ULONG) NOT_BUILT, TAG_DONE),
	    Child, lv_hd = HSpace (0),
	    PageEnd;

    return VGroup,
	Child, lv_hd = MUI_NewObject (MUIC_Listview, MUIA_CycleChain, TRUE,
	    MUIA_Listview_List, li_hd = MUI_NewObject (MUIC_List, InputListFrame,
		MUIA_List_ConstructHook, MUIV_List_ConstructHook_String,
		MUIA_List_DestructHook,  MUIV_List_DestructHook_String,
		MUIA_List_DisplayHook,   (ULONG) &hd_display_hook,
		MUIA_List_Format,        (ULONG) "BAR,BAR,BAR,BAR,",
		MUIA_List_Title,         TRUE,
		TAG_DONE),
	    TAG_DONE),
	Child, HGroup,
	    Child, bt_hddir  = mk_button ("Add Directory..."),
	    Child, bt_hdfile = mk_button ("Add Hardfile..."),
	    Child, bt_hddel  = mk_button ("Remove"),
	    End,
	Child, HGroup,
	    Child, bt_hdnew  = mk_button ("Create Hardfile..."),
	    Child, Label1 ((ULONG) "Size:"),
	    Child, cy_hdsize = mk_cycle (hdsize_names),
	    End,
	Child, gr_hd = VGroup, GroupFrameT ("Selected drive"),
	    Child, HGroup,
		Child, Label2 ((ULONG) "Path:"),
		Child, st_hdpath = mk_string (MAXPATH),
		Child, bt_hdpath = mk_small ("..."),
		End,
	    Child, HGroup,
		Child, Label2 ((ULONG) "Device:"),
		Child, st_hddev = mk_string (32),
		Child, Label2 ((ULONG) "Volume:"),
		Child, st_hdvol = mk_string (32),
		Child, Label2 ((ULONG) "Boot pri:"),
		Child, st_hdpri = mk_number (),
		End,
	    Child, HGroup,
		Child, labelled_check (&ck_hdwrite, "Writable"),
		Child, HSpace (0),
		Child, HGroup,
		    Child, Label2 ((ULONG) "Sectors"),
		    Child, st_hdsec = mk_number (),
		    Child, Label2 ((ULONG) "Heads"),
		    Child, st_hdsurf = mk_number (),
		    Child, Label2 ((ULONG) "Reserved"),
		    Child, st_hdres = mk_number (),
		    Child, Label2 ((ULONG) "Block"),
		    Child, st_hdblk = mk_number (),
		    End,
		End,
	    End,
	End;
}

static Object *page_display (void)
{
    return PageStart,
	Child, ColGroup (2), GroupFrameT ("Screen"),
	    Child, Label1 ((ULONG) "Display on:"),
	    Child, cy_screen = mk_cycle (scr_names),
	    Child, Label2 ((ULONG) "Own screen:"),
	    Child, HGroup,
		Child, tx_scrmode = mk_text (),
		Child, bt_scrmode = mk_small ("Select..."),
		Child, bt_scrauto = mk_small ("Automatic"),
		End,
	    Child, Label2 ((ULONG) "Size:"),
	    Child, HGroup,
		Child, st_width = MUI_NewObject (MUIC_String, StringFrame, MUIA_String_Accept, (ULONG) "0123456789",
						 MUIA_String_MaxLen, 5, MUIA_CycleChain, TRUE, TAG_DONE),
		Child, Label2 ((ULONG) "x"),
		Child, st_height = MUI_NewObject (MUIC_String, StringFrame, MUIA_String_Accept, (ULONG) "0123456789",
						  MUIA_String_MaxLen, 5, MUIA_CycleChain, TRUE, TAG_DONE),
		Child, Label2 ((ULONG) "Automatic screen:"),
		Child, st_scrsize = MUI_NewObject (MUIC_String, StringFrame, MUIA_String_Accept, (ULONG) "0123456789x",
						   MUIA_String_MaxLen, 10, MUIA_CycleChain, TRUE,
						   MUIA_ShortHelp, (ULONG) "Size of our own screen in the mode \"Automatic\",\nfor example 1920x1080. Empty: the size of the picture.", TAG_DONE),
		End,
	    Child, Label1 ((ULONG) "Scaling:"),
	    Child, cy_scaling = mk_cycle (scl_names),
	    Child, Label1 ((ULONG) "Scanlines:"),
	    Child, HGroup,
		Child, cy_scanlines = mk_cycle (scn_names),
		Child, Label1 ((ULONG) "Line mode:"),
		Child, cy_linemode = mk_cycle (lin_names),
		End,
	    Child, Label1 ((ULONG) "Refresh:"),
	    Child, cy_frame = mk_cycle (frm_names),
	    End,
	Child, HGroup,
	    Child, VGroup, GroupFrameT ("Settings"),
		Child, labelled_check (&ck_lores, "Low resolution"),
		Child, labelled_check (&ck_aspect, "Correct aspect ratio"),
		Child, labelled_check (&ck_dither, "Dither on 256 colours"),
		Child, labelled_check (&ck_smooth, "Smooth scaling"),
		End,
	    Child, VGroup, GroupFrameT ("Centering"),
		Child, labelled_check (&ck_hcenter, "Horizontal"),
		Child, labelled_check (&ck_vcenter, "Vertical"),
		Child, VSpace (0),
		End,
	    End,
	PageEnd;
}

static Object *page_sound (void)
{
    return PageStart,
	Child, ColGroup (2), GroupFrameT ("Sound Emulation"),
	    Child, Label1 ((ULONG) "Sound:"),
	    Child, cy_sound = mk_cycle (snd_names),
	    Child, Label2 ((ULONG) "AHI mode:"),
	    Child, HGroup,
		Child, tx_ahimode = mk_text (),
		Child, bt_ahimode = mk_small ("Select..."),
		End,
	    Child, Label1 ((ULONG) "Channels:"),
	    Child, cy_channels = mk_cycle (chn_names),
	    Child, Label1 ((ULONG) "Frequency:"),
	    Child, cy_freq = mk_cycle (frq_names),
	    Child, Label1 ((ULONG) "Interpolation:"),
	    Child, cy_interpol = mk_cycle (int_names),
	    Child, Label1 ((ULONG) "Volume:"),
	    Child, sl_volume = mk_percent (100),
	    Child, Label1 ((ULONG) "Stereo separation:"),
	    Child, sl_separation = mk_percent (10),
	    Child, Label1 ((ULONG) "Buffer:"),
	    Child, cy_latency = mk_cycle (lat_names),
	    End,
	HAVE_SOUND ? TAG_IGNORE : Child, HAVE_SOUND ? 0 : (ULONG) MUI_NewObject (MUIC_Text,
	    MUIA_Text_Contents, (ULONG) NOT_BUILT, TAG_DONE),
	PageEnd;
}

static Object *page_ports (void)
{
    return PageStart,
	Child, ColGroup (2), GroupFrameT ("Mouse and Joystick Settings"),
	    Child, Label1 ((ULONG) "Port 1:"),
	    Child, HGroup,
		Child, cy_port0 = mk_cycle (prt_names),
		Child, cy_auto0 = mk_cycle (aut_names),
		End,
	    Child, Label1 ((ULONG) "Port 2:"),
	    Child, HGroup,
		Child, cy_port1 = mk_cycle (prt_names),
		Child, cy_auto1 = mk_cycle (aut_names),
		End,
	    Child, Label1 ((ULONG) "Autofire speed:"),
	    Child, cy_autorate = mk_cycle (rate_names),
	    End,
	Child, VGroup, GroupFrameT ("Mouse"),
	    Child, labelled_check (&ck_follow, "The emulated pointer follows the pointer of Workbench"),
	    Child, MUI_NewObject (MUIC_Text, MUIA_Text_Contents, (ULONG)
		"For games without the system's pointer: Ctrl, left Alt and G.", TAG_DONE),
	    End,
	Child, MUI_NewObject (MUIC_Text, MUIA_Text_Contents, (ULONG)
	    "\33cA joystick in the mouse port takes Workbench's right button.\n"
	    "USB pads: the USB stack puts them into the joystick port.", TAG_DONE),
	PageEnd;
}

static Object *page_cd (void)
{
    return PageStart,
	Child, VGroup, GroupFrameT ("CD image (ISO, CUE with BIN or WAV)"),
	    Child, HGroup,
		Child, Label2 ((ULONG) "File:"),
		Child, st_cd = mk_string (MAXPATH),
		Child, bt_cd = mk_small ("..."),
		Child, bt_cddel = mk_small ("Eject"),
		End,
	    Child, tx_cdinfo = mk_text (),
	    End,
	Child, VGroup, GroupFrameT ("Drive"),
	    Child, HGroup,
		Child, Label1 ((ULONG) "Speed of the CD32 drive:"),
		Child, cy_cdspeed = mk_cycle (cds_names),
		End,
	    Child, labelled_check (&ck_scsi, "CD-ROM drive for Workbench (uaescsi.device, unit 0)"),
	    Child, HGroup,
		Child, Label2 ((ULONG) "CD32/CDTV saved data file:"),
		Child, st_nvram = mk_string (MAXPATH),
		Child, bt_nvram = mk_small ("..."),
		End,
	    End,
	Child, MUI_NewObject (MUIC_Text, MUIA_Text_Contents, (ULONG)
	    "\33cA CD32 or CDTV needs an extended ROM\n"
	    "(page ROM, or Quickstart). The numeric pad is the\n"
	    "pad of the CD32: 5 or 0 red, . blue, 7 green, 9 yellow,\n"
	    "/ play, 1 reverse, 3 forward.", TAG_DONE),
	PageEnd;
}

static Object *page_misc (void)
{
    return PageStart,
	Child, VGroup, GroupFrameT ("Miscellaneous Options"),
	    Child, labelled_check (&ck_leds, "Status line with drive and power LEDs"),
	    Child, labelled_check (&ck_illegal, "Log illegal memory accesses"),
	    End,
	Child, HGroup, GroupFrameT ("Saved States"), MUIA_Group_SameSize, TRUE,
	    Child, bt_stload = mk_button ("Load state..."),
	    Child, bt_stsave = mk_button ("Save state..."),
	    Child, bt_shot   = mk_button ("Screenshot"),
	    End,
	Child, MUI_NewObject (MUIC_Text, MUIA_Text_Contents, (ULONG)
	    "\33cLoad state also starts WarpUAE. In its window:\n"
	    "Ctrl, left Alt and 0-9 on the numeric pad load,\n"
	    "with right Shift they save.", TAG_DONE),
	PageEnd;
}

static void on_press (Object *o, ULONG id)
{
    DoMethod (o, MUIM_Notify, MUIA_Pressed, FALSE, app, 2, MUIM_Application_ReturnID, id);
}

static void on_change (Object *o, ULONG attr, ULONG id)
{
    DoMethod (o, MUIM_Notify, attr, MUIV_EveryTime, app, 2, MUIM_Application_ReturnID, id);
}

static int build (void)
{
    Object *buttons;
    int i, n;

    if (!(tree_class = MUI_CreateCustomClass (NULL, MUIC_List, NULL, sizeof (struct TreeData), tree_dispatcher)))
	return 0;
    if (!(key_class = MUI_CreateCustomClass (NULL, MUIC_Text, NULL, sizeof (struct KeyData), key_dispatcher)))
	return 0;
    for (n = 0; n < (int) TREE_COUNT; n++)
	tree_source[n] = &tree_entries[n];

    buttons = HGroup,
	Child, HGroup, MUIA_Group_SameSize, TRUE, MUIA_Weight, 40,
	    Child, bt_reset  = mk_button ("Reset"),
	    Child, bt_quit   = mk_button ("Quit"),
	    End,
	Child, HSpace (0),
	Child, HGroup, MUIA_Group_SameSize, TRUE, MUIA_Weight, 60,
	    Child, bt_start  = mk_button ("Start"),
	    Child, bt_cancel = mk_button ("Cancel"),
	    Child, bt_help   = mk_button ("Help"),
	    End,
	End;

    app = ApplicationObject,
	MUIA_Application_Title,       (ULONG) "WarpUAE",
	MUIA_Application_Version,     (ULONG) version_tag,
	MUIA_Application_Copyright,   (ULONG) "GNU General Public License",
	MUIA_Application_Author,      (ULONG) "WarpUAE contributors",
	MUIA_Application_Description, (ULONG) "Settings for WarpUAE",
	MUIA_Application_Base,        (ULONG) "EUAEGUI",
	MUIA_Application_SingleTask,  TRUE,
	SubWindow, win = WindowObject,
	    MUIA_Window_Title, (ULONG) "WarpUAE Prefs",
	    MUIA_Window_ID,    MAKE_ID ('M', 'A', 'I', 'N'),
	    WindowContents, VGroup,
		Child, HGroup,
		    Child, MUI_NewObject (MUIC_Listview,
			MUIA_Weight, 0,
			MUIA_CycleChain, TRUE,
			MUIA_Listview_ScrollerPos, MUIV_Listview_ScrollerPos_None,
			MUIA_Listview_List, tree = NewObject (tree_class->mcc_Class, NULL,
			    InputListFrame,
			    MUIA_List_AdjustWidth, TRUE,
			    MUIA_List_AdjustHeight, TRUE,
			    MUIA_List_SourceArray, (ULONG) tree_source,
			    MUIA_List_MinLineHeight, ICON_H + 1,
			    MUIA_List_DisplayHook, (ULONG) &tree_display_hook,
			    TAG_DONE),
			TAG_DONE),
		    Child, pages = PageGroup, GroupFrame,
			Child, page_about (),
			Child, page_paths (),
			Child, page_quickstart (),
			Child, page_configs (),
			Child, page_cpu (),
			Child, page_chipset (),
			Child, page_rom (),
			Child, page_ram (),
			Child, page_floppy (),
			Child, page_hard (),
			Child, page_display (),
			Child, page_sound (),
			Child, page_ports (),
			Child, page_misc (),
			Child, page_swapper (),
			Child, page_keys (),
			Child, page_cd (),
			End,
		    End,
		Child, buttons,
		End,
	    End,
	End;
    if (!app)
	return 0;

    DoMethod (win, MUIM_Notify, MUIA_Window_CloseRequest, TRUE, app, 2, MUIM_Application_ReturnID, ID_CANCEL);
    on_change (tree, MUIA_List_Active, ID_TREE);
    on_press (bt_reset, ID_RESET);
    on_press (bt_quit, ID_QUIT);
    DoMethod (app, MUIM_Notify, MUIA_Application_DoubleStart, TRUE, app, 2, MUIM_Application_ReturnID, ID_AGAIN);
    DoMethod (app, MUIM_Notify, MUIA_Application_Iconified, TRUE, app, 2, MUIM_Application_ReturnID, ID_HIDDEN);
    on_press (bt_start, ID_START);
    on_press (bt_cancel, ID_CANCEL);
    on_press (bt_help, ID_HELP);

    on_press (bt_rompath, ID_ROMPATH);
    on_press (bt_floppypath, ID_FLOPPYPATH);
    on_press (bt_confpath, ID_CONFPATH);
    on_press (bt_uae, ID_UAE);
    on_change (st_rompath, MUIA_String_Acknowledge, ID_ROMSCAN);
    on_change (st_confpath, MUIA_String_Acknowledge, ID_PATHS);

    on_change (cy_model, MUIA_Cycle_Active, ID_MODEL);
    for (n = 0; n < QS_MODELS; n++)
	on_change (cy_conf[n], MUIA_Cycle_Active, ID_CONF);
    on_change (sl_compat, MUIA_Numeric_Value, ID_COMPAT);
    on_change (ck_ntsc[0], MUIA_Selected, ID_NTSC0);
    on_change (ck_ntsc[1], MUIA_Selected, ID_NTSC1);

    on_change (li_conf, MUIA_List_Active, ID_CONFPICK);
    DoMethod (lv_conf, MUIM_Notify, MUIA_Listview_DoubleClick, TRUE, app, 2, MUIM_Application_ReturnID, ID_CONFLOAD);
    on_press (bt_confload, ID_CONFLOAD);
    on_press (bt_confsave, ID_CONFSAVE);
    on_press (bt_confdel, ID_CONFDEL);

    if (HAVE_AUTOCONFIG) {
	on_change (li_hd, MUIA_List_Active, ID_HDPICK);
	on_press (bt_hddir,  ID_HDDIR);
	on_press (bt_hdfile, ID_HDFILE);
	on_press (bt_hdnew,  ID_HDNEW);
	on_press (bt_hddel,  ID_HDDEL);
	on_press (bt_hdpath, ID_HDPATH);
	on_change (ck_hdwrite, MUIA_Selected, ID_HDEDIT);
	on_change (st_hdpath, MUIA_String_Contents, ID_HDEDIT);
	on_change (st_hddev,  MUIA_String_Contents, ID_HDEDIT);
	on_change (st_hdvol,  MUIA_String_Contents, ID_HDEDIT);
	on_change (st_hdpri,  MUIA_String_Contents, ID_HDEDIT);
	on_change (st_hdsec,  MUIA_String_Contents, ID_HDEDIT);
	on_change (st_hdsurf, MUIA_String_Contents, ID_HDEDIT);
	on_change (st_hdres,  MUIA_String_Contents, ID_HDEDIT);
	on_change (st_hdblk,  MUIA_String_Contents, ID_HDEDIT);
    }

    on_press (bt_scrmode, ID_SCRMODE);
    on_press (bt_scrauto, ID_SCRAUTO);
    on_press (bt_ahimode, ID_AHIMODE);
    on_press (bt_ext, ID_EXTSEL);
    on_press (bt_extdel, ID_EXTDEL);
    on_change (st_ext, MUIA_String_Acknowledge, ID_EXTSTR);
    on_press (bt_cd, ID_CDSEL);
    on_press (bt_cddel, ID_CDDEL);
    on_change (st_cd, MUIA_String_Acknowledge, ID_CDSTR);
    on_press (bt_nvram, ID_NVSEL);
    on_press (bt_cart, ID_CARTSEL);
    on_press (bt_cartdel, ID_CARTDEL);
    on_change (st_cart, MUIA_String_Acknowledge, ID_CARTSTR);
    on_press (bt_freeze, ID_FREEZE);
    on_press (bt_stload, ID_STLOAD);
    on_press (bt_stsave, ID_STSAVE);
    on_press (bt_shot, ID_SHOT);
    on_press (bt_swapadd, ID_SWAPADD);
    on_press (bt_swapdel, ID_SWAPDEL);
    for (n = 0; n < 4; n++)
	on_press (bt_swapdf[n], ID_SWAPDF0 + n);
    DoMethod (lv_swap, MUIM_Notify, MUIA_Listview_DoubleClick, TRUE, app, 2, MUIM_Application_ReturnID, ID_SWAPDBL);
    on_press (bt_adfnew, ID_ADFNEW);
    on_press (bt_mapkey, ID_MAPKEY);
    on_press (bt_mapadd, ID_MAPADD);
    on_press (bt_mapdel, ID_MAPDEL);
    on_press (bt_rom, ID_ROMSEL);
    on_change (st_rom, MUIA_String_Acknowledge, ID_ROMSTR);
    DoMethod (lv_roms, MUIM_Notify, MUIA_Listview_DoubleClick, TRUE, app, 2, MUIM_Application_ReturnID, ID_ROMPICK);
    on_press (bt_romscan, ID_ROMSCAN);

    for (i = 0; i < 2; i++)
	for (n = 0; n < 4; n++) {
	    struct Drive *d = &drv[i][n];
	    ULONG id = ID_DRIVE + i * 64 + n * 8;
	    if (!d->file)
		continue;
	    if (d->enable)
		on_change (d->enable, MUIA_Selected, id + DRV_ENABLE);
	    if (d->type)
		on_change (d->type, MUIA_Cycle_Active, id + DRV_TYPE);
	    on_press (d->select, id + DRV_SELECT);
	    on_change (d->wprot, MUIA_Selected, id + DRV_WPROT);
	    on_press (d->info, id + DRV_INFO);
	    on_press (d->eject, id + DRV_EJECT);
	    on_change (d->file, MUIA_String_Acknowledge, id + DRV_FILE);
	}

    if (!HAVE_SOUND) {
	set (cy_sound, MUIA_Disabled, TRUE);
	set (cy_channels, MUIA_Disabled, TRUE);
	set (cy_freq, MUIA_Disabled, TRUE);
	set (cy_interpol, MUIA_Disabled, TRUE);
	set (cy_latency, MUIA_Disabled, TRUE);
	set (sl_volume, MUIA_Disabled, TRUE);
	set (sl_separation, MUIA_Disabled, TRUE);
	set (bt_ahimode, MUIA_Disabled, TRUE);
    }
    if (!HAVE_AUTOCONFIG) {
	set (cy_fast, MUIA_Disabled, TRUE);
	set (cy_z3, MUIA_Disabled, TRUE);
	set (cy_rtg, MUIA_Disabled, TRUE);
	set (lv_hd, MUIA_Disabled, TRUE);
    }
    return 1;
}

/***************************************************************************
 * Main loop
 */

static void select_path (Object *o, const char *title, int dirs)
{
    char path[MAXPATH];
    strncpy (path, strget (o), MAXPATH - 1);
    path[MAXPATH - 1] = 0;
    if (request_file (title, path, "PROGDIR:", NULL, dirs))
	set (o, MUIA_String_Contents, (ULONG) path);
}

static void set_rom (const char *path)
{
    cfg_set ("kickstart_rom_file", path);
    show_rom ();
}

/* Returns 0 to leave the program */
static int handle_event (ULONG id)
{
    char path[MAXPATH];
    char *name;
    LONG n;

    switch (id) {
	case 0:
	    break;
	case ID_QUIT:
	    if (uae_running) {
		if (!ask ("_Quit|_Cancel", "Quit the emulator, too?"))
		    break;
		detach ();
		send_command ("!quit");
		uae_running = 0;
	    }
	    return 0;
	case MUIV_Application_ReturnID_Quit:
	    return 0;
	case ID_CANCEL:
	    if (!uae_running)
		return 0;
	    copy_lines (&config, running);
	    config_to_gui ();
	    hide_window ();
	    break;
	case ID_START:
	    if (uae_running)
		apply_changes ();
	    else
		start_uae (NULL);
	    break;
	case ID_RESET:
	    if ((n = ask ("_Reset|_Hard reset|_Cancel", "Reset the emulated Amiga?")))
		send_command (n == 1 ? "!reset" : "!hardreset");
	    break;
	case ID_AGAIN:	/* started again, by the user or by an emulator which does not know us */
	    if (!uae_running && FindPort (UAE_PORTNAME)) {
		copy_lines (&running, config);
		attach ();
	    }
	    show_window ();
	    break;
	case ID_HIDDEN:	/* by the iconify gadget or Exchange */
	    if (uae_running)
		send_command ("!resume");
	    break;
	case ID_HELP:
	    help ();
	    break;
	case ID_TREE:
	    n = xget (tree, MUIA_List_Active);
	    if (n >= 0 && n < (LONG) TREE_COUNT)
		set (pages, MUIA_Group_ActivePage, tree_entries[n].page);
	    break;

	case ID_SCRMODE:
	    select_screen_mode ();
	    break;
	case ID_SCRAUTO:
	    cfg_set (SCREEN_MODE, "");
	    show_modes ();
	    break;
	case ID_AHIMODE:
	    select_ahi_mode ();
	    break;

	case ID_EXTSEL:
	    strncpy (path, cfg_get ("kickstart_ext_rom_file", ""), MAXPATH - 1);
	    path[MAXPATH - 1] = 0;
	    if (request_file ("Select the extended ROM", path, strget (st_rompath), "#?.rom", 0)) {
		cfg_set ("kickstart_ext_rom_file", path);
		show_ext ();
	    }
	    break;
	case ID_EXTSTR:
	    cfg_set ("kickstart_ext_rom_file", strget (st_ext));
	    show_ext ();
	    break;
	case ID_EXTDEL:
	    cfg_set ("kickstart_ext_rom_file", "");
	    show_ext ();
	    break;
	case ID_CDSEL:
	    strncpy (path, cfg_get ("cdimage0", ""), MAXPATH - 1);
	    path[MAXPATH - 1] = 0;
	    if (request_file ("Select a CD image", path, strget (st_floppypath), "#?.(iso|cue|bin|img)", 0)) {
		cfg_set ("cdimage0", path);
		show_cd ();
	    }
	    break;
	case ID_CDSTR:
	    cfg_set ("cdimage0", strget (st_cd));
	    show_cd ();
	    break;
	case ID_CDDEL:
	    cfg_set ("cdimage0", "");
	    show_cd ();
	    break;
	case ID_NVSEL:
	    strncpy (path, strget (st_nvram), MAXPATH - 1);
	    path[MAXPATH - 1] = 0;
	    if (request_file ("File for the saved data", path, "PROGDIR:", NULL, 0))
		set (st_nvram, MUIA_String_Contents, path);
	    break;

	case ID_CARTSEL:
	    strncpy (path, cfg_get ("cart_file", ""), MAXPATH - 1);
	    path[MAXPATH - 1] = 0;
	    if (request_file ("Select the ROM of a cartridge", path, strget (st_rompath), NULL, 0)) {
		cfg_set ("cart_file", path);
		show_cart ();
	    }
	    break;
	case ID_CARTSTR:
	    strncpy (path, strget (st_cart), MAXPATH - 1);
	    path[MAXPATH - 1] = 0;
	    cfg_set ("cart_file", path);
	    show_cart ();
	    break;
	case ID_CARTDEL:
	    cfg_set ("cart_file", "");
	    show_cart ();
	    break;
	case ID_FREEZE:
	    freeze ();
	    break;
	case ID_STLOAD:
	    saved_state (0);
	    break;
	case ID_STSAVE:
	    saved_state (1);
	    break;
	case ID_SHOT:
	    send_command ("!screenshot");
	    message ("The picture was saved as screenshotNNN.png\nin the drawer of WarpUAE, see uae.log.");
	    break;
	case ID_SWAPADD: swap_add (); break;
	case ID_SWAPDEL: swap_remove (); break;
	case ID_SWAPDBL: swap_insert (0); break;
	case ID_SWAPDF0:
	case ID_SWAPDF1:
	case ID_SWAPDF2:
	case ID_SWAPDF3: swap_insert (id - ID_SWAPDF0); break;
	case ID_ADFNEW:  create_disk (); break;
	case ID_MAPKEY:
	    nnset (cy_mapsrc, MUIA_Cycle_Active, 0);
	    DoMethod (tx_mapkey, MUIM_Key_Wait);
	    break;
	case ID_MAPADD: add_map (); break;
	case ID_MAPDEL: remove_map (); break;

	case ID_ROMPATH:
	    select_path (st_rompath, "Select the drawer with your ROMs", 1);
	    scan_roms ();
	    break;
	case ID_ROMSCAN:
	    scan_roms ();
	    break;
	case ID_FLOPPYPATH:
	    select_path (st_floppypath, "Select the drawer with your floppy images", 1);
	    break;
	case ID_CONFPATH:
	    select_path (st_confpath, "Select the drawer for configurations", 1);
	    scan_configs ();
	    break;
	case ID_PATHS:
	    scan_configs ();
	    break;
	case ID_UAE:
	    select_path (st_uae, "Select the WarpUAE program", 0);
	    break;

	case ID_MODEL:
	    show_model (xget (cy_model, MUIA_Cycle_Active));
	    apply_quickstart ();
	    break;
	case ID_CONF:
	    apply_quickstart ();
	    break;
	case ID_COMPAT:
	    apply_compat ();
	    break;
	case ID_NTSC0:
	case ID_NTSC1:
	    n = xget (ck_ntsc[id - ID_NTSC0], MUIA_Selected);
	    cfg_set ("ntsc", n ? "true" : "false");
	    nnset (ck_ntsc[1 - (id - ID_NTSC0)], MUIA_Selected, n);
	    break;

	case ID_CONFPICK:
	    name = NULL;
	    DoMethod (li_conf, MUIM_List_GetEntry, MUIV_List_GetEntry_Active, &name);
	    if (name)
		set (st_confname, MUIA_String_Contents, (ULONG) name);
	    break;
	case ID_CONFLOAD:
	    if (config_path (path))
		load_config (path);
	    break;
	case ID_CONFSAVE:
	    save_config ();
	    break;
	case ID_CONFDEL:
	    delete_config ();
	    break;

	case ID_HDPICK: show_hd (); break;
	case ID_HDEDIT: edit_hd (); break;
	case ID_HDDIR:  add_hd (0); break;
	case ID_HDFILE: add_hd (1); break;
	case ID_HDNEW:  add_hd (2); break;
	case ID_HDDEL:  remove_hd (); break;
	case ID_HDPATH: change_hd_path (); break;

	case ID_ROMSEL:
	    strncpy (path, cfg_get ("kickstart_rom_file", ""), MAXPATH - 1);
	    path[MAXPATH - 1] = 0;
	    if (request_file ("Select a Kickstart ROM", path, strget (st_rompath), "#?.rom", 0))
		set_rom (path);
	    break;
	case ID_ROMSTR:
	    strncpy (path, strget (st_rom), MAXPATH - 1);
	    path[MAXPATH - 1] = 0;
	    set_rom (path);
	    break;
	case ID_ROMPICK:
	    n = xget (li_roms, MUIA_List_Active);
	    if (n >= 0 && n < rom_count)
		set_rom (roms[n].path);
	    break;

	default:
	    if (id >= ID_DRIVE && id < ID_DRIVE + 128) {
		id -= ID_DRIVE;
		drive_event (id / 64, id / 8 % 8, id % 8);
	    }
    }
    return 1;
}

/* E-UAE has signalled us */
static void handle_status (void)
{
    ULONG r = status->us_Request;

    status->us_Request = UGR_NONE;
    if (r == UGR_EXIT) {
	uae_running = 0;
	update_buttons ();
	show_window ();
    } else if (r == UGR_SHOW)
	show_window ();
    else if (r == UGR_HIDE)
	set (app, MUIA_Application_Iconified, TRUE);
    else if (r >= UGR_FLOPPY && r < UGR_FLOPPY + 4) {
	show_window ();
	select_disk (r - UGR_FLOPPY);
	hide_window ();
    }
}

static int real_main (int argc, char **argv)
{
    struct Process *me = (struct Process *) FindTask (NULL);
    APTR old_window;
    int ok, other, port_added = 0;
    ULONG sigs = 0;
    int ret = 20;

    if (!(MUIMasterBase = OpenLibrary (MUIMASTER_NAME, 19))) {
	static struct EasyStruct es = { sizeof es, 0, "WarpUAE", "The GUI needs MUI 3.8 or newer.", "OK" };
	EasyRequestArgs (NULL, &es, NULL, NULL);
	return 20;
    }
    /* Whoever started us may close the window it has left us */
    old_window = me->pr_WindowPtr;
    me->pr_WindowPtr = NULL;
    DeleteFile (LOG_FILE);
    status = AllocVec (sizeof *status, MEMF_PUBLIC | MEMF_CLEAR);
    status_sig = AllocSignal (-1);
    reply_port = CreateMsgPort ();

    ok = status && status_sig != -1 && reply_port && build ();
    /* MUI tells the one which is already running (ID_AGAIN), but not us why it failed */
    Forbid ();
    other = FindPort (GUI_PORTNAME) != NULL;
    if (app && !other) {
	reply_port->mp_Node.ln_Name = GUI_PORTNAME;
	AddPort (reply_port);
	port_added = 1;
    }
    Permit ();
    if (ok) {
	ret = 0;
	load_lines (&prefs, PREFS_FILE);
	set (st_rompath,    MUIA_String_Contents, (ULONG) get_line (prefs, "rom_path", "PROGDIR:"));
	set (st_floppypath, MUIA_String_Contents, (ULONG) get_line (prefs, "floppy_path", "PROGDIR:"));
	set (st_confpath,   MUIA_String_Contents, (ULONG) get_line (prefs, "config_path", "PROGDIR:Configurations"));
	set (st_uae,        MUIA_String_Contents, (ULONG) get_line (prefs, "uae", "PROGDIR:uae"));
	set (ck_quickstart, MUIA_Selected, is_true (get_line (prefs, "quickstart", "true")));

	if (argc > 1) {
	    if (!load_lines (&config, argv[1]))
		message ("Cannot load\n%s", argv[1]);
	} else
	    load_lines (&config, DEFAULT_CONFIG);
	config_to_gui ();
	show_compat ();
	show_model (0);
	scan_roms ();
	scan_configs ();
	if (FindPort (UAE_PORTNAME)) {
	    copy_lines (&running, config);
	    attach ();
	}
	update_buttons ();

	/* the page follows through the notification */
	set (tree, MUIA_List_Active, xget (ck_quickstart, MUIA_Selected) ? TREE_QUICKSTART : TREE_ABOUT);
	set (win, MUIA_Window_Open, TRUE);
	if (!xget (win, MUIA_Window_Open))
	    ret = 20;
	else
	    for (;;) {
		ULONG id = DoMethod (app, MUIM_Application_NewInput, &sigs);
		if (!handle_event (id))
		    break;
		if (sigs) {
		    sigs = Wait (sigs | SIGBREAKF_CTRL_C | 1UL << status_sig);
		    if (sigs & SIGBREAKF_CTRL_C)
			break;
		    if (sigs & 1UL << status_sig)
			handle_status ();
		}
	    }
	step ("exit: event loop left");
	save_prefs ();
	step ("exit: settings saved");
	if (!uae_running && config) {
	    gui_to_config ();
	    save_lines (config, DEFAULT_CONFIG);
	    step ("exit: configuration saved");
	}
	if (uae_running) {
	    detach ();
	    step ("exit: detached");
	}
	set (win, MUIA_Window_Open, FALSE);
	step ("exit: window closed");
    }
    if (app)
	MUI_DisposeObject (app);
    if (tree_class)
	MUI_DeleteCustomClass (tree_class);
    if (key_class)
	MUI_DeleteCustomClass (key_class);
    step ("exit: MUI objects disposed");
    if (status)
	FreeVec (status);
    if (port_added)
	RemPort (reply_port);
    if (reply_port) {
	drain_replies ();
	DeleteMsgPort (reply_port);
    }
    if (status_sig != -1)
	FreeSignal (status_sig);
    CloseLibrary (MUIMasterBase);
    me->pr_WindowPtr = old_window;
    if (ret && !app && !other) {
	static struct EasyStruct es = { sizeof es, 0, "WarpUAE", "Cannot create the user interface.", "OK" };
	EasyRequestArgs (NULL, &es, NULL, NULL);
    }
    return ret;
}

/* MUI needs far more than the 4 KB a shell gives us. Everything used while the
 * stacks are swapped is static, so no code depends on the old stack frame. */
static struct StackSwapStruct sss;
static int    main_argc, main_ret;
static char **main_argv;

static void __attribute__ ((noinline)) call_main (void)
{
    main_ret = real_main (main_argc, main_argv);
}

int main (int argc, char **argv)
{
    static UBYTE *stack;

    if (!(stack = AllocMem (STACK_SIZE, MEMF_PUBLIC)))
	return 20;
    memset (stack, STACK_FILL, STACK_SIZE);
    sss.stk_Lower   = stack;
    sss.stk_Upper   = (ULONG) stack + STACK_SIZE;
    sss.stk_Pointer = (APTR) sss.stk_Upper;
    main_argc = argc;
    main_argv = argv;

    /* One asm block: the compiler must not touch the stack in between */
    __asm volatile (
	"movel	%0,%%a6\n\t"
	"lea	%1,%%a0\n\t"
	"jsr	%%a6@(-732)\n\t"	/* StackSwap */
	"jsr	%2\n\t"
	"movel	%0,%%a6\n\t"
	"lea	%1,%%a0\n\t"
	"jsr	%%a6@(-732)"
	: : "m" (SysBase), "m" (sss), "m" (*call_main)
	: "d0", "d1", "a0", "a1", "a6", "cc", "memory");

    {
	char buf[80];
	ULONG i = 64;	/* the system may mark the lower end */

	while (i < STACK_SIZE && stack[i] == STACK_FILL)
	    i++;
	sprintf (buf, "exit: done, stack used %lu of %lu", (unsigned long) (STACK_SIZE - i), (unsigned long) STACK_SIZE);
	step (buf);
    }
    FreeMem (stack, STACK_SIZE);
    return main_ret;
}
