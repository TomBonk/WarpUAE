/*
 * UAE - The Un*x Amiga Emulator
 *
 * CDTV DMAC/CDROM controller emulation
 *
 * Copyright 2004/2007-2010 Toni Wilen
 *
 * This is the CDTV of WinUAE without its thread, SCSI option, front panel and memory
 * card. The drive is an image file (blkdev-image.c), so everything is done at once.
 */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "events.h"
#include "memory.h"
#include "custom.h"
#include "newcpu.h"
#include "gui.h"
#include "savestate.h"
#include "cdimage.h"
#include "cdtv.h"

/* DMAC CNTR bits. */
#define CNTR_TCEN               (1<<7)
#define CNTR_PREST              (1<<6)
#define CNTR_PDMD               (1<<5)
#define CNTR_INTEN              (1<<4)
#define CNTR_DDIR               (1<<3)
/* ISTR bits. */
#define ISTR_INTX               (1<<8)
#define ISTR_INT_F              (1<<7)
#define ISTR_INTS               (1<<6)
#define ISTR_E_INT              (1<<5)
#define ISTR_INT_P              (1<<4)
#define ISTR_UE_INT             (1<<3)
#define ISTR_OE_INT             (1<<2)
#define ISTR_FF_FLG             (1<<1)
#define ISTR_FE_FLG             (1<<0)

#define MODEL_NAME "MATSHITA0.96"
#define SUB_CHANNEL_SIZE 96
#define dma_mask 0x00ffffff
#define dma_put_byte put_byte

/* Audio status of the drive */
#define AUDIO_STATUS_NOT_SUPPORTED 0x00
#define AUDIO_STATUS_IN_PROGRESS   0x11
#define AUDIO_STATUS_PAUSED        0x12
#define AUDIO_STATUS_PLAY_COMPLETE 0x13
#define AUDIO_STATUS_NO_STATUS     0x15

extern int  cdtv_enabled;	/* cia.c */
extern void cdtv_battram_reset (void);

static int configured;		/* bank of the DMAC */
static uae_u8 dmacmemory[128];

static struct cdimage_toc toc;
static int last_cd_position, play_start, play_end;
static uae_u8 cd_audio_status;

static uae_u8 dmac_istr, dmac_cntr;
static uae_u16 dmac_dawr;
static uae_u32 dmac_acr;
static int dmac_wtc;
static int dmac_dma;

static int activate_stch, cdrom_command_done;
static int stch_delay;		/* lines until activate_stch */
static int play_delay;		/* lines until the music starts */
static int cdrom_sector, cdrom_sectors, cdrom_length, cdrom_offset;
static int cd_playing, cd_paused, cd_motor, cd_media, cd_error, cd_finished, cd_isready;
static int disc_id;

static int cdtv_hsync, dma_finished, dma_pending, dma_wait, cdtv_sectorsize;
static uae_u16 dac_control_data_format;
static int frontpanel;

static uae_u8 cdrom_command_input[16];
static int cdrom_command_cnt_in;
static int cdrom_command_cnt_out, cdrom_command_size_out;
static uae_u8 cdrom_command_output[16];

static uae_u8 tp_a, tp_b, tp_c, tp_ad, tp_bd, tp_cd;
static uae_u8 tp_imask, tp_cr, tp_air, tp_ilatch, tp_ilatch2;
static int volstrobe1, volstrobe2;

// scor = subchannel frame
// sbcp = subchannel data byte
static int stch, sten, scor, sbcp;

static int subcodeoffset;	/* -1: not ready, -2: all of it was read */
static uae_u8 subtransferbuf[SUB_CHANNEL_SIZE];

static void do_stch (void);

static uae_u8 frombcd (uae_u8 v)
{
    return (v >> 4) * 10 + (v & 15);
}

static int fromlongbcd (const uae_u8 *p)
{
    return (frombcd (p[0]) << 16) | (frombcd (p[1]) << 8) | frombcd (p[2]);
}

/* convert minutes, seconds and frames -> logical sector number */
static int msf2lsn (int msf)
{
    return ((msf >> 16) & 255) * 60 * 75 + ((msf >> 8) & 255) * 75 + (msf & 255) - 150;
}

/* convert logical sector number -> minutes, seconds and frames */
static int lsn2msf (int sectors)
{
    sectors += 150;
    return ((sectors / (75 * 60)) << 16) | (((sectors / 75) % 60) << 8) | (sectors % 75);
}

static void INT2 (void)
{
    INTREQ_0 (0x8000 | 0x0008);
}

static void subreset (void)
{
    subcodeoffset = -1;
    sbcp = 0;
    scor = 0;
}

static void get_toc (void)
{
    cdimage_get_toc (&toc);
    last_cd_position = toc.start[toc.tracks];
}

static void cdaudiostop (void)
{
    cd_finished = 0;
    cd_audio_status = AUDIO_STATUS_NO_STATUS;
    if (cd_playing) {
	cd_audio_status = AUDIO_STATUS_PLAY_COMPLETE;
	cd_finished = 1;
    }
    cd_playing = 0;
    cd_paused = 0;
    cd_motor = 0;
    play_delay = 0;
    cdimage_pause (0);
    cdimage_stop ();
}

static int pause_audio (int pause)
{
    cdimage_pause (pause);
    if (!cd_playing) {
	cd_paused = 0;
	cd_audio_status = AUDIO_STATUS_NO_STATUS;
	return 0;
    }
    cd_paused = pause;
    cd_audio_status = pause ? AUDIO_STATUS_PAUSED : AUDIO_STATUS_IN_PROGRESS;
    subreset ();
    return 1;
}

static int read_sectors (int start, int length)
{
    if (cd_playing)
	cdaudiostop ();
    cdrom_sector = start;
    cdrom_sectors = length;
    cdrom_offset = start * cdtv_sectorsize;
    cdrom_length = length * cdtv_sectorsize;
    cd_motor = 1;
    cd_audio_status = AUDIO_STATUS_NOT_SUPPORTED;
    return 0;
}

static int ismedia (void)
{
    return cdimage_media ();
}

static void startplay (int start, int end)
{
    play_start = start;
    play_end   = end;
    subreset ();
    cdimage_pause (0);
    cdimage_stop ();
    play_delay = 312 * 50 / 10;
    if (!cd_motor) {
	cd_motor = 1;
	activate_stch = 1;
    }
}

static int play_cdtrack (const uae_u8 *p)
{
    int track_start = p[1];
    int track_end = p[3];

    if (track_start == 0 && track_end == 0)
	return 0;
    if (track_start < 1 || track_start > toc.tracks) {
	cdaudiostop ();
	cd_error = 1;
	activate_stch = 1;
	write_log ("CDTV: illegal start track %d\n", track_start);
	return 0;
    }
    startplay (toc.start[track_start - 1],
	       track_end >= 1 && track_end <= toc.tracks ? toc.start[track_end - 1] : last_cd_position);
    return 0;
}

static int play_cd (const uae_u8 *p)
{
    int start = (p[1] << 16) | (p[2] << 8) | p[3];
    int end = (p[4] << 16) | (p[5] << 8) | p[6];

    if (p[0] == 0x09) /* end is length in lsn-mode */
	end += start;
    if (start == 0 && end == 0) {
	int was = cd_playing;

	cdaudiostop ();
	cd_finished = was;
	cd_audio_status = AUDIO_STATUS_NO_STATUS;
	cd_error = 1;
	activate_stch = 1;
	return 0;
    }
    if (p[0] != 0x09) { /* msf */
	start = msf2lsn (start);
	if (end < 0x00ffffff)
	    end = msf2lsn (end);
    }
    if (end >= 0x00ffffff || end > last_cd_position)
	end = last_cd_position;
    startplay (start, end);
    return 0;
}

static int cdrom_subq (uae_u8 *out, int msflsn)
{
    uae_u8 s[12];
    int trackpos, diskpos;

    cdimage_subq (cdimage_position (), s);
    trackpos = fromlongbcd (s + 3);
    diskpos  = fromlongbcd (s + 7);
    if (!msflsn) {
	trackpos = msf2lsn (trackpos) + 150;
	diskpos  = msf2lsn (diskpos);
    }
    out[0] = cd_audio_status;
    out[1] = (s[0] >> 4) | (s[0] << 4);
    out[2] = frombcd (s[1]); // track
    out[3] = frombcd (s[2]); // index
    out[4] = 0;
    out[5] = diskpos >> 16;
    out[6] = diskpos >> 8;
    out[7] = diskpos;
    out[8] = 0;
    out[9] = trackpos >> 16;
    out[10] = trackpos >> 8;
    out[11] = trackpos;
    out[12] = 0;
    return 13;
}

static int cdrom_info (uae_u8 *out)
{
    int size;

    if (!ismedia ())
	return -1;
    cd_motor = 1;
    out[0] = 1;
    out[1] = toc.tracks;
    size = lsn2msf (last_cd_position);
    out[2] = size >> 16;
    out[3] = size >> 8;
    out[4] = size >> 0;
    cd_finished = 1;
    return 5;
}

static int read_toc (int track, int msflsn, uae_u8 *out)
{
    int lsn;

    if (!ismedia ())
	return -1;
    cd_motor = 1;
    if (track >= 1 && track <= toc.tracks)
	lsn = toc.start[track - 1];
    else if (track == 0xa2)
	lsn = last_cd_position;
    else
	return -1;
    out[0] = 0;
    out[1] = (1 << 4) | (toc.data[track == 0xa2 ? toc.tracks - 1 : track - 1] ? 4 : 0);
    out[2] = track;
    out[3] = toc.tracks;
    out[4] = 0;
    if (msflsn)
	lsn = lsn2msf (lsn);
    out[5] = lsn >> 16;
    out[6] = lsn >> 8;
    out[7] = lsn >> 0;
    cd_finished = 1;
    return 8;
}

static int cdrom_modeset (uae_u8 *cmd)
{
	int sectorsize = (cmd[2] << 8) | cmd[3];
	if (sectorsize != 512 && sectorsize != 1024 && sectorsize != 2048 && sectorsize != 2052 && sectorsize != 2336 && sectorsize != 2340) {
		write_log ("CDTV: tried to set unknown sector size %d\n", sectorsize);
		cd_error = 1;
		return 0;
	}
	cdtv_sectorsize = sectorsize;
	return 0;
}

static void cdrom_command_accepted (int size, uae_u8 *cdrom_command_input, int *cdrom_command_cnt_in)
{
	cdrom_command_size_out = size;
	*cdrom_command_cnt_in = 0;
	cdrom_command_cnt_out = 0;
	cdrom_command_done = 1;
}

static void cdrom_command (uae_u8 b)
{
	uae_u8 *s;

	cdrom_command_input[cdrom_command_cnt_in] = b;
	cdrom_command_cnt_in++;
	s = cdrom_command_input;

	switch (cdrom_command_input[0])
	{
	case 0x00:
	case 0x80:
		if (cdrom_command_cnt_in == 2) {
			cdrom_command_output[0] = 0xaa;
			cdrom_command_output[1] = 0x55;
			cdrom_command_accepted(2, s, &cdrom_command_cnt_in);
		}
		break;
	case 0x01: /* seek */
		if (cdrom_command_cnt_in == 7) {
			cdrom_command_accepted (0, s, &cdrom_command_cnt_in);
			cd_finished = 1;
			stch_delay = currprefs.cd_speed ? 312 * 25 : 1;
		}
		break;
	case 0x02: /* read */
		if (cdrom_command_cnt_in == 7) {
			read_sectors ((s[1] << 16) | (s[2] << 8) | (s[3] << 0), (s[4] << 8) | (s[5] << 0));
			cdrom_command_accepted (0, s, &cdrom_command_cnt_in);
		}
		break;
	case 0x04: /* motor on */
		if (cdrom_command_cnt_in == 7) {
			cd_motor = 1;
			cdrom_command_accepted (0, s, &cdrom_command_cnt_in);
			cd_finished = 1;
		}
		break;
	case 0x05: /* motor off */
		if (cdrom_command_cnt_in == 7) {
			cd_motor = 0;
			cdrom_command_accepted (0, s, &cdrom_command_cnt_in);
			cd_finished = 1;
		}
		break;
	case 0x09: /* play (lsn) */
	case 0x0a: /* play (msf) */
		if (cdrom_command_cnt_in == 7) {
			cdrom_command_accepted (play_cd (cdrom_command_input), s, &cdrom_command_cnt_in);
		}
		break;
	case 0x0b:
		if (cdrom_command_cnt_in == 7) {
			cdrom_command_accepted (play_cdtrack (cdrom_command_input), s, &cdrom_command_cnt_in);
		}
		break;
	case 0x81:
		if (cdrom_command_cnt_in == 1) {
			uae_u8 flag = 0;
			if (!cd_isready)
				flag |= 1 << 0; // 01
			if (cd_playing)
				flag |= 1 << 2; // 04
			if (cd_finished)
				flag |= 1 << 3; // 08
			if (cd_error)
				flag |= 1 << 4; // 10
			if (cd_motor)
				flag |= 1 << 5; // 20
			if (cd_media)
				flag |= 1 << 6; // 40
			cdrom_command_output[0] = flag;
			cdrom_command_accepted (1, s, &cdrom_command_cnt_in);
			cd_finished = 0;
		}
		break;
	case 0x82:
		if (cdrom_command_cnt_in == 7) {
			if (cd_error)
				cdrom_command_output[2] |= 1 << 4;
			cd_error = 0;
			cd_isready = 0;
			cdrom_command_accepted (6, s, &cdrom_command_cnt_in);
			cd_finished = 1;
		}
		break;
	case 0x83:
		if (cdrom_command_cnt_in == 7) {
			memcpy (cdrom_command_output, MODEL_NAME, sizeof MODEL_NAME - 1); 
			cdrom_command_accepted (sizeof MODEL_NAME - 1, s, &cdrom_command_cnt_in);
			cd_finished = 1;
		}
		break;
	case 0x84: /* mode set */
		if (cdrom_command_cnt_in == 7) {
			cdrom_command_accepted (cdrom_modeset (cdrom_command_input), s, &cdrom_command_cnt_in);
			cd_finished = 1;
		}
		break;
	case 0x85: /* mode sense */
		if (cdrom_command_cnt_in == 1) {
			cdrom_command_output[0] = cdtv_sectorsize >> 8;
			cdrom_command_output[1] = cdtv_sectorsize >> 0;
			cdrom_command_accepted(2, s, &cdrom_command_cnt_in);
		}
		break;
	case 0x86: /* capacity */
		if (cdrom_command_cnt_in == 1) {
			int size = last_cd_position - 1;
			cdrom_command_output[0] = size >> 16;
			cdrom_command_output[1] = size >> 8;
			cdrom_command_output[2] = size >> 0;
			cdrom_command_output[3] = cdtv_sectorsize >> 8;
			cdrom_command_output[4] = cdtv_sectorsize >> 0;
			if (!ismedia ()) {
				cd_error = 1;
			}
			cdrom_command_accepted(!ismedia () ? -1 : 5, s, &cdrom_command_cnt_in);
		}
		break;
	case 0x87: /* subq */
		if (cdrom_command_cnt_in == 7) {
			cdrom_command_accepted (cdrom_subq (cdrom_command_output, cdrom_command_input[1] & 2), s, &cdrom_command_cnt_in);
		}
		break;
	case 0x88:
		if (cdrom_command_cnt_in == 1) {
			memset(cdrom_command_output, 0, 14);
			cdrom_command_accepted(14, s, &cdrom_command_cnt_in);
		}
		break;
	case 0x89:
		if (cdrom_command_cnt_in == 7) {
			cdrom_command_accepted (cdrom_info (cdrom_command_output), s, &cdrom_command_cnt_in);
		}
		break;
	case 0x8a: /* read toc */
		if (cdrom_command_cnt_in == 7) {
			cdrom_command_accepted (read_toc (cdrom_command_input[2], cdrom_command_input[1] & 2, cdrom_command_output), s, &cdrom_command_cnt_in);
		}
		break;
	case 0x8b:
		if (cdrom_command_cnt_in == 7) {
			pause_audio (s[1] == 0x00 ? 1 : 0);
			cdrom_command_accepted (0, s, &cdrom_command_cnt_in);
			cd_finished = 1;
		}
		break;
	case 0xa2:
		if (cdrom_command_cnt_in == 1) {
			cdrom_command_output[0] = 0;
			cdrom_command_output[1] = 0;
			cdrom_command_output[2] = 0;
			cdrom_command_output[3] = 0;
			cdrom_command_accepted(4, s, &cdrom_command_cnt_in);
		}
		break;
	case 0xa3: /* front panel */
		if (cdrom_command_cnt_in == 7) {
			frontpanel = s[1] ? 1 : 0;
			cdrom_command_accepted (0, s, &cdrom_command_cnt_in);
			cd_finished = 1;
		}
		break;
	default:
		write_log ("unknown CDROM command %02X!\n", s[0]);
		cd_error = 1;
		cdrom_command_accepted (0, s, &cdrom_command_cnt_in);
		break;
	}
}


static void do_dma (void)
{
    uae_u8 raw[2352];
    const uae_u8 *data;
    int have = -1, cnt;

    if (dma_finished) {		/* the last one is not signalled yet */
	dma_pending = 1;
	return;
    }
    dma_pending = 0;
    if (!cdtv_sectorsize)
	return;
    cnt = dmac_wtc;
    dma_wait += currprefs.cd_speed == 0 ? 1 : cnt / 1024 * 208 + 1;
    data = raw + (cdtv_sectorsize == 2048 || cdtv_sectorsize == 2336 ? 16 : 12);
    for (; cnt > 0 && dmac_dma; cnt--) {
	int sector = cdrom_offset / cdtv_sectorsize, at = cdrom_offset % cdtv_sectorsize;

	if (sector != have) {
	    if (cdtv_sectorsize < 2048 || !cdimage_is_data (sector) || !cdimage_read_raw (sector, raw)) {
		cd_error = 1;
		activate_stch = 1;
		write_log ("CDTV: CD read error, sector %d, size %d\n", sector, cdtv_sectorsize);
		break;
	    }
	    have = sector;
	    gui_cd_led (1);
	}
	put_byte (dmac_acr & dma_mask, data[at]);
	put_byte ((dmac_acr + 1) & dma_mask, data[at + 1]);
	dmac_acr += 2;
	cdrom_length -= 2;
	cdrom_offset += 2;
    }
    dmac_wtc = 0;
    dmac_dma = 0;
    dma_finished = 1;
    cd_finished = 1;
}

static uae_u8 get_tp_c (void)
{
	uae_u8 v = (sbcp ? 0 : (1 << 0)) | (scor ? 0 : (1 << 1)) |
		(stch ? 0 : (1 << 2)) | (sten ? 0 : (1 << 3) | (1 << 4));
	return v;
}
static uae_u8 get_tp_c_level (void)
{
	uae_u8 v = (sbcp == 1 ? 0 : (1 << 0)) | (scor == 1 ? 0 : (1 << 1)) |
		(stch == 1 ? 0 : (1 << 2)) | (sten == 1 ? 0 : (1 << 3)) | (1 << 4);
	if (sten == 1)
		sten = -1;
	if (scor == 1)
		scor = -1;
	if (sbcp == 1)
		sbcp = -1;
	return v;
}

static void tp_check_interrupts (void)
{
	/* MC = 1 ? */
	if ((tp_cr & 1) != 1) {
		get_tp_c_level ();
		return;
	}

	tp_ilatch |= get_tp_c_level () ^ 0x1f;
	stch = 0;
	if (!(tp_ilatch & (1 << 5)) && (tp_ilatch & tp_imask)) {
		tp_air = 0;
		int mask = 0x10;
		while (((tp_ilatch & tp_imask) & mask) == 0)
			mask >>= 1;
		tp_air |= tp_ilatch & mask;
		tp_ilatch |= 1 << 5; // IRQ
		tp_ilatch2 = tp_ilatch & mask;
		tp_ilatch &= ~mask;
	}
	if (tp_ilatch & (1 << 5))
		INT2 ();
}

// MC=1, C lines 0-4 = input irq lines, 5 = irq out, 6-7 IO

static void tp_bput (int addr, uae_u8 v)
{
	switch (addr)
	{
	case 0:
		tp_a = v;
		break;
	case 1:
		tp_b = v;
		break;
	case 2:
		if (tp_cr & 1) {
			// 0 = clear, 1 = ignored
			tp_ilatch &= 0xe0 | v;
		} else {
			tp_c = get_tp_c () & ~tp_cd;
			tp_c |= v & tp_cd;
			if (tp_c & (1 << 5))
				INT2 ();
		}
		break;
	case 3:
		tp_ad = v;
		break;
	case 4:
		tp_bd = v;
		break;
	case 5:
		// data direction (mode=0), interrupt mask (mode=1)
		if (tp_cr & 1) {
			tp_imask = v & 0x1f;
		} else {
			tp_cd = v;
		}
		break;
	case 6:
		tp_cr = v;
		break;
	case 7:
		tp_air = v;
		break;
	}
	if (!volstrobe1 && ((tp_b >> 6) & 1)) {
		dac_control_data_format >>= 1;
		dac_control_data_format |= ((tp_b >> 5) & 1) << 11;
		volstrobe1 = 1;
	} else if (volstrobe1 && !((tp_b >> 6) & 1)) {
		volstrobe1 = 0;
	}
	if (!volstrobe2 && ((tp_b >> 7) & 1)) {
		cdimage_volume ((dac_control_data_format & 1023) * 100 / 1023);
		volstrobe2 = 1;
	} else if (volstrobe2 && !((tp_b >> 7) & 1)) {
		volstrobe2 = 0;
	}
	tp_check_interrupts ();
}


/* As it comes from the disc: bit 7 of each byte is P, bit 6 is Q */
static void new_subcode (void)
{
    uae_u8 q[12];
    int i;

    cdimage_subq (cdimage_position (), q);
    for (i = 0; i < SUB_CHANNEL_SIZE; i++)
	subtransferbuf[i] = (q[i >> 3] >> (7 - (i & 7))) & 1 ? 0x40 : 0;
}

#define SUBCODE_LINES 2
static int subcode_activecnt, subcode_event;

static void subcode_interrupt (void)
{
    subcode_event = 0;
    if (subcodeoffset < -1)
	return;
    if (scor < 0) {
	scor = 0;
	tp_check_interrupts ();
    }
    subcode_activecnt--;
    if (subcode_activecnt > 0 && (sbcp || scor)) {
	subcode_event = SUBCODE_LINES;
	return;
    }
    if (sbcp && scor == 0) {
	sbcp = 0;
	// CD+G interrupt didn't read data fast enough, just abort until next packet
	return;
    }
    if (subcodeoffset >= 0) {
	sbcp = 1;
	tp_check_interrupts ();
    }
    subcode_activecnt = 2;
    subcode_event = SUBCODE_LINES;
}

static uae_u8 tp_bget (int addr)
{
	uae_u8 v = 0;
	switch (addr)
	{
	case 0:
		// A = subchannel byte input from serial to parallel converter
		if (subcodeoffset < 0 || subcodeoffset >= SUB_CHANNEL_SIZE) {
			v = 0;
		} else {
			v = subtransferbuf[subcodeoffset];
			tp_a = 0;
			tp_a |= (v >> 7) & 1;
			tp_a |= (v >> 5) & 2;
			tp_a |= (v >> 3) & 4;
			tp_a |= (v >> 1) & 8;
			tp_a |= (v << 1) & 16;
			tp_a |= (v << 3) & 32;
			tp_a |= (v << 5) & 64;
			tp_a |= (v << 7) & 128;
			v = tp_a;
			sbcp = 0;
			subcodeoffset++;
			if (subcodeoffset >= SUB_CHANNEL_SIZE) {
				subcodeoffset = -2;
			}
		}
		break;
	case 1:
		v = tp_b;
		break;
	case 2:
		if (tp_cr & 1) {
			v = tp_ilatch | tp_ilatch2;
		} else {
			v = get_tp_c ();
		}
		break;
	case 3:
		v = tp_ad;
		break;
	case 4:
		v = tp_bd;
		break;
	case 5:
		// data direction (mode=0), interrupt mask (mode=1)
		if (tp_cr & 1)
			v = tp_imask;
		else
			v = tp_cd;
		break;
	case 6:
		v = tp_cr;
		break;
	case 7:
		v = tp_air;
		if (tp_cr & 1) {
			tp_ilatch &= ~(1 << 5);
			tp_ilatch2 = 0;
		}
		tp_air = 0;
		break;
	}

	tp_check_interrupts ();

	return v;
}


static void cdtv_checkint (void)
{
    if ((dmac_cntr & CNTR_INTEN) && (dmac_istr & ISTR_E_INT))
	INT2 ();
}

void rethink_cdtv (void)
{
    cdtv_checkint ();
    if (tp_ilatch & (1 << 5))
	INT2 ();
}

static void check_media (void)
{
    int m = ismedia ();

    if (m && cd_media && disc_id != cdimage_id ())
	m = 0;		/* another disc: the old one has to go first */
    disc_id = cdimage_id ();
    if (m != cd_media) {
	write_log ("CDTV: media changed = %d\n", m);
	cd_media = m;
	get_toc ();
	activate_stch = 1;
	if (cd_playing) {
	    cd_error = 1;
	    cdaudiostop ();
	}
    }
}

/* Has the music started or ended? */
static void check_audio (void)
{
    int status;

    if (play_delay > 0) {
	if (--play_delay == 0) {
	    if (cdimage_play (play_start, play_end)) {
		cd_playing = 1;
		cd_audio_status = AUDIO_STATUS_IN_PROGRESS;
	    } else {
		cd_error = 1;
		cd_audio_status = AUDIO_STATUS_NO_STATUS;
	    }
	    activate_stch = 1;
	}
	return;
    }
    if (!cd_playing)
	return;
    status = cdimage_status ();
    if (status == CDIMAGE_FINISHED) {
	cd_playing = 0;
	cd_finished = 1;
	cd_paused = 0;
	cd_audio_status = AUDIO_STATUS_PLAY_COMPLETE;
	activate_stch = 1;
    }
}

void CDTV_hsync_handler (void)
{
    static int subchannelcounter, subqcnt;
    int cntmax;

    if (!cdtv_enabled || configured <= 0)
	return;

    cdtv_hsync++;

    if (dma_pending && !dma_finished)
	do_dma ();
    if (dma_wait > 0)
	dma_wait--;
    if (dma_wait == 0 && dma_finished) {
	if ((dmac_cntr & (CNTR_INTEN | CNTR_TCEN)) == (CNTR_INTEN | CNTR_TCEN))
	    dmac_istr |= ISTR_INT_P | ISTR_E_INT;
	dma_finished = 0;
	cdtv_hsync = -1;
    }
    cdtv_checkint ();

    if (cdrom_command_done) {
	cdrom_command_done = 0;
	sten = 1;
	stch = 0;
	tp_check_interrupts ();
    }

    if (sten < 0) {
	sten--;
	if (sten < -3)
	    sten = 0;
    }

    check_audio ();
    if (stch_delay > 0 && --stch_delay == 0)
	activate_stch = 1;
    if (subcode_event > 0 && --subcode_event == 0)
	subcode_interrupt ();

    cntmax = (int) maxvpos * vblank_hz / 75 - 2;
    if (subchannelcounter > 0)
	subchannelcounter--;
    if (subchannelcounter <= 0) {
	if (cd_playing && !cd_paused) {
	    new_subcode ();
	    sbcp = 0;
	    scor = 1;
	    subcodeoffset = 0;
	    subcode_activecnt = 5;
	    subcode_event = SUBCODE_LINES;
	    tp_check_interrupts ();
	    subchannelcounter = cntmax;
	} else if (!scor && !cd_playing) {
	    // frame interrupts happen all the time motor is running
	    scor = 1;
	    tp_check_interrupts ();
	    scor = 0;
	    subchannelcounter = cntmax;
	}
    }

    if (cdtv_hsync < cntmax && cdtv_hsync >= 0)
	return;
    cdtv_hsync = 0;

    if (cd_playing)
	gui_cd_led (1);
    if (--subqcnt < 0) {
	subqcnt = 75;
	check_media ();
    }
    if (activate_stch)
	do_stch ();
}

static void do_stch (void)
{
    if ((tp_cr & 1) && !(tp_air & (1 << 2))) {
	stch = 1;
	activate_stch = 0;
	tp_check_interrupts ();
    }
}

static void cdtv_reset_int (void)
{
    cdaudiostop ();
    cd_media = 0;
    cd_error = 0;
    cd_finished = 0;
    stch = 1;
    stch_delay = 0;
    dma_finished = dma_pending = dma_wait = 0;
    frontpanel = 1;
}

static uae_u32 dmac_lget (uaecptr) REGPARAM;
static uae_u32 dmac_wget (uaecptr) REGPARAM;
static uae_u32 dmac_bget (uaecptr) REGPARAM;
static void dmac_lput (uaecptr, uae_u32) REGPARAM;
static void dmac_wput (uaecptr, uae_u32) REGPARAM;
static void dmac_bput (uaecptr, uae_u32) REGPARAM;

static uae_u32 dmac_bget2 (uaecptr addr)
{
	static uae_u8 last_out;
	uae_u8 v = 0;

	if (addr < 0x40)
		return dmacmemory[addr];

	if (addr >= 0xb0 && addr < 0xc0)
		return tp_bget ((addr - 0xb0) / 2);

	switch (addr)
	{
	case 0x41:
		v = dmac_istr;
		if (v)
			v |= ISTR_INT_P;
		dmac_istr &= ~0xf;
		break;
	case 0x43:
		v = dmac_cntr;
		break;
	case 0x91:
		break;
	case 0x93:
		break;
	case 0xa1:
		sten = 0;
		if (cdrom_command_cnt_out >= 0) {
			v = last_out = cdrom_command_output[cdrom_command_cnt_out];
			cdrom_command_output[cdrom_command_cnt_out++] = 0;
			if (cdrom_command_cnt_out >= cdrom_command_size_out) {
				cdrom_command_size_out = 0;
				cdrom_command_cnt_out = -1;
				sten = 0;
				tp_check_interrupts ();
			} else {
				sten = 1;
				tp_check_interrupts ();
			}
		} else {
			write_log ("CDTV: command register read while empty\n");
			v = last_out;
		}
		break;
	case 0xe8:
	case 0xe9:
		dmac_istr |= ISTR_FE_FLG;
		break;
		/* XT IO */
	case 0xa3:
	case 0xa5:
	case 0xa7:
		v = 0xff;
		break;
	}


	return v;
}

static void dmac_bput2 (uaecptr addr, uae_u32 b)
{
	if (addr >= 0xb0 && addr < 0xc0) {
		tp_bput ((addr - 0xb0) / 2, b);
		return;
	}


	switch (addr)
	{
	case 0x43:
		dmac_cntr = b;
		if (dmac_cntr & CNTR_PREST)
			cdtv_reset_int ();
		break;
	case 0x80:
		dmac_wtc &= 0x00ffffff;
		dmac_wtc |= b << 24;
		break;
	case 0x81:
		dmac_wtc &= 0xff00ffff;
		dmac_wtc |= b << 16;
		break;
	case 0x82:
		dmac_wtc &= 0xffff00ff;
		dmac_wtc |= b << 8;
		break;
	case 0x83:
		dmac_wtc &= 0xffffff00;
		dmac_wtc |= b << 0;
		break;
	case 0x84:
		dmac_acr &= 0x00ffffff;
		dmac_acr |= b << 24;
		break;
	case 0x85:
		dmac_acr &= 0xff00ffff;
		dmac_acr |= b << 16;
		break;
	case 0x86:
		dmac_acr &= 0xffff00ff;
		dmac_acr |= b << 8;
		break;
	case 0x87:
		dmac_acr &= 0xffffff01;
		dmac_acr |= (b & ~ 1) << 0;
		break;
	case 0x8e:
		dmac_dawr &= 0x00ff;
		dmac_dawr |= b << 8;
		break;
	case 0x8f:
		dmac_dawr &= 0xff00;
		dmac_dawr |= b << 0;
		break;
	case 0x91:
		break;
	case 0x93:
		break;
	case 0xa1:
		cdrom_command (b);
		break;
	case 0xe0:
	case 0xe1:
		if (!dmac_dma) {
			dmac_dma = 1;
			if (!(dmac_cntr & CNTR_PDMD))	/* not for SCSI */
				do_dma ();
		}
		break;
	case 0xe2:
	case 0xe3:
		dmac_dma = 0;
		dma_finished = dma_pending = 0;
		break;
	case 0xe4:
	case 0xe5:
		dmac_istr = 0;
		cdtv_checkint();
		break;
	case 0xe8:
	case 0xe9:
		dmac_istr |= ISTR_FE_FLG;
		break;
	}

	tp_check_interrupts ();
}

static uae_u32 REGPARAM2 dmac_lget (uaecptr addr)
{
	uae_u32 v;
	addr &= 65535;
	v = (dmac_bget2 (addr) << 24) | (dmac_bget2 (addr + 1) << 16) |
		(dmac_bget2 (addr + 2) << 8) | (dmac_bget2 (addr + 3));
	return v;
}

static uae_u32 REGPARAM2 dmac_wget (uaecptr addr)
{
	uae_u32 v;
	addr &= 65535;
	v = (dmac_bget2 (addr) << 8) | dmac_bget2 (addr + 1);
	return v;
}

static uae_u32 REGPARAM2 dmac_bget (uaecptr addr)
{
	uae_u32 v;
	addr &= 65535;
	v = dmac_bget2 (addr);
	return v;
}

static void REGPARAM2 dmac_lput (uaecptr addr, uae_u32 l)
{
	addr &= 65535;
	dmac_bput2 (addr, l >> 24);
	dmac_bput2 (addr + 1, l >> 16);
	dmac_bput2 (addr + 2, l >> 8);
	dmac_bput2 (addr + 3, l);
}

static void REGPARAM2 dmac_wput (uaecptr addr, uae_u32 w)
{
	addr &= 65535;
	dmac_bput2 (addr, w >> 8);
	dmac_bput2 (addr + 1, w);
}

static void REGPARAM2 dmac_bput (uaecptr addr, uae_u32 b)
{
	dmac_bput2 (addr & 65535, b & 0xff);
}


addrbank dmac_bank = {
    dmac_lget, dmac_wget, dmac_bget,
    dmac_lput, dmac_wput, dmac_bput,
    default_xlate, default_check, NULL
};

/***************************************************************************
 * Interface
 */

void cdtv_reset (void)
{
    if (!cdtv_enabled)
	return;
    cdtv_battram_reset ();
    cdimage_pause (0);
    cdimage_stop ();
    if (savestate_state == STATE_RESTORE)
	return;
    cdrom_command_cnt_out = -1;
    cdrom_command_cnt_in = 0;
    cdrom_command_done = 0;
    activate_stch = 0;
    dmac_istr = dmac_cntr = dmac_dma = dmac_wtc = 0;
    cdtv_reset_int ();
    configured = 0;
    cdtv_sectorsize = 2048;
    tp_a = tp_b = tp_c = tp_ad = tp_bd = tp_cd = 0;
    tp_imask = tp_cr = tp_air = tp_ilatch = tp_ilatch2 = 0;
    stch = sten = scor = sbcp = 0;
    subcodeoffset = -1;
    subcode_event = 0;
}

/* The board as Kickstart sees it, for expansion.c */
void cdtv_autoconfig (void (*write) (uaecptr, uae_u32))
{
    int i;

    (*write) (0x00, 0xc0 | 0x01);
    (*write) (0x04, 0x03);
    (*write) (0x08, 0x40);
    (*write) (0x10, 0x02);
    (*write) (0x14, 0x02);
    for (i = 0x18; i <= 0x24; i += 4)
	(*write) (i, 0x00);		/* serial number */
}

void cdtv_map (int bank, const uae_u8 *memory)
{
    configured = bank;
    memcpy (dmacmemory, memory, 0x40);
    map_banks (&dmac_bank, bank, 1, 0x10000);
    write_log ("CDTV: controller at %x0000\n", bank);
}

#ifdef SAVESTATE

uae_u8 *save_cdtv (uae_u32 *len)
{
    uae_u8 *dst, *dstbak;
    unsigned int i;

    if (!cdtv_enabled)
	return 0;
    dstbak = dst = malloc (300);
    save_u32 (1);
    save_u8 (configured);
    for (i = 0; i < 0x40; i++)
	save_u8 (dmacmemory[i]);
    save_u8 (dmac_istr);
    save_u8 (dmac_cntr);
    save_u16 (dmac_dawr);
    save_u32 (dmac_wtc);
    save_u32 (dmac_acr);
    save_u8 (dmac_dma);
    save_u8 (tp_a);
    save_u8 (tp_b);
    save_u8 (tp_c);
    save_u8 (tp_ad);
    save_u8 (tp_bd);
    save_u8 (tp_cd);
    save_u8 (tp_cr);
    save_u8 (tp_air);
    save_u8 (tp_imask);
    save_u8 (tp_ilatch);
    save_u8 (tp_ilatch2);
    save_u32 ((cd_playing ? 1 : 0) | (cd_paused ? 2 : 0) | (cd_media ? 4 : 0)
	| (cd_motor ? 8 : 0) | (cd_error ? 16 : 0) | (cd_finished ? 32 : 0) | (cdrom_command_done ? 64 : 0)
	| (activate_stch ? 128 : 0) | (sten ? 256 : 0) | (stch ? 512 : 0) | (frontpanel ? 1024 : 0)
	| (dma_finished ? 2048 : 0) | (dma_pending ? 4096 : 0));
    save_u16 (dac_control_data_format);
    save_u32 (cd_playing ? cdimage_position () : play_start);
    save_u32 (play_end);
    save_u32 (play_delay);
    save_u32 (stch_delay);
    save_u32 (dma_wait);
    save_u32 (cdrom_offset);
    save_u32 (cdrom_length);
    save_u8 (cd_audio_status);
    for (i = 0; i < sizeof cdrom_command_input; i++)
	save_u8 (cdrom_command_input[i]);
    for (i = 0; i < sizeof cdrom_command_output; i++)
	save_u8 (cdrom_command_output[i]);
    save_u8 (cdrom_command_cnt_in);
    save_u8 (cdrom_command_cnt_out);
    save_u8 (cdrom_command_size_out);
    save_u16 (cdtv_sectorsize);
    *len = dst - dstbak;
    return dstbak;
}

const uae_u8 *restore_cdtv (const uae_u8 *src)
{
    unsigned int i;
    uae_u32 v;

    restore_u32 ();
    configured = restore_u8 ();
    for (i = 0; i < 0x40; i++)
	dmacmemory[i] = restore_u8 ();
    dmac_istr = restore_u8 ();
    dmac_cntr = restore_u8 ();
    dmac_dawr = restore_u16 ();
    dmac_wtc = restore_u32 ();
    dmac_acr = restore_u32 ();
    dmac_dma = restore_u8 ();
    tp_a = restore_u8 ();
    tp_b = restore_u8 ();
    tp_c = restore_u8 ();
    tp_ad = restore_u8 ();
    tp_bd = restore_u8 ();
    tp_cd = restore_u8 ();
    tp_cr = restore_u8 ();
    tp_air = restore_u8 ();
    tp_imask = restore_u8 ();
    tp_ilatch = restore_u8 ();
    tp_ilatch2 = restore_u8 ();
    v = restore_u32 ();
    cd_playing = (v & 1) != 0;
    cd_paused = (v & 2) != 0;
    cd_media = (v & 4) != 0;
    cd_motor = (v & 8) != 0;
    cd_error = (v & 16) != 0;
    cd_finished = (v & 32) != 0;
    cdrom_command_done = (v & 64) != 0;
    activate_stch = (v & 128) != 0;
    sten = (v & 256) != 0;
    stch = (v & 512) != 0;
    frontpanel = (v & 1024) != 0;
    dma_finished = (v & 2048) != 0;
    dma_pending = (v & 4096) != 0;
    dac_control_data_format = restore_u16 ();
    play_start = restore_u32 ();
    play_end = restore_u32 ();
    play_delay = restore_u32 ();
    stch_delay = restore_u32 ();
    dma_wait = restore_u32 ();
    cdrom_offset = restore_u32 ();
    cdrom_length = restore_u32 ();
    cd_audio_status = restore_u8 ();
    for (i = 0; i < sizeof cdrom_command_input; i++)
	cdrom_command_input[i] = restore_u8 ();
    for (i = 0; i < sizeof cdrom_command_output; i++)
	cdrom_command_output[i] = restore_u8 ();
    cdrom_command_cnt_in = restore_u8 ();
    cdrom_command_cnt_out = (uae_s8) restore_u8 ();
    cdrom_command_size_out = restore_u8 ();
    cdtv_sectorsize = restore_u16 ();
    return src;
}

void restore_cdtv_finish (void)
{
    if (!cdtv_enabled)
	return;
    if (configured > 0)
	map_banks (&dmac_bank, configured, 1, 0x10000);
    get_toc ();
    disc_id = cdimage_id ();
    volstrobe1 = volstrobe2 = 1;
    subreset ();
    subcode_event = 0;
    cdimage_volume ((dac_control_data_format & 1023) * 100 / 1023);
    if (cd_playing) {
	cd_playing = cdimage_play (play_start, play_end);
	if (cd_paused)
	    cdimage_pause (1);
    }
}

#endif /* SAVESTATE */
