/*
 * Protocol between E-UAE and its GUI (gui-mui/uaegui.c).
 *
 * E-UAE has a public exec port UAE_PORTNAME. The GUI sends struct UaeGuiMsg;
 * every message is replied. Commands:
 *
 *   "option=value"  config file line, takes effect as far as E-UAE can
 *                   change that option while running
 *   "!reset" "!hardreset" "!quit"
 *   "!hdclear"      forget all hard drives, before a new list of them is sent as
 *                   option=value. Takes effect with the next hard reset
 *   "!save file"    save the state; gm_Status comes back as NULL if it failed
 *   "!load file"    load a saved state
 *   "!screenshot"   the picture as PNG next to E-UAE
 *   "!freeze"       press the button of the cartridge; NULL if there is none
 *   "!attach"       gm_Status points to a struct UaeGuiStatus which E-UAE
 *                   may use until "!detach"
 *   "!detach"
 *   "!resume"       go on after a pause which came with UGR_SHOW; is sent
 *                   whenever the GUI is hidden
 *
 * Both structures have the same layout for 68k and PPC compilers.
 */
#ifndef EUAE_GUIPORT_H
#define EUAE_GUIPORT_H

#define UAE_PORTNAME "E-UAE"		/* the old name of WarpUAE */

#define UAEGUI_MAXCMD 512

extern int start_program (const char *name, const char *args);	/* the emulator only */

struct UaeGuiStatus {
    volatile ULONG us_Request;	/* what the user asked for in E-UAE, UGR_xxx */
    APTR           us_Task;	/* signal this task ... */
    ULONG          us_SigMask;	/* ... with this mask after setting us_Request */
};

#define UGR_NONE   0
#define UGR_SHOW   1	/* open the GUI */
#define UGR_FLOPPY 2	/* +n: select an image for DFn */
#define UGR_HIDE   99	/* the user went on without the GUI */
#define UGR_EXIT   100	/* E-UAE is gone, us_Status is no longer used */

struct UaeGuiMsg {
    struct Message       gm_Msg;
    char                *gm_Command;
    struct UaeGuiStatus *gm_Status;
};

#endif
