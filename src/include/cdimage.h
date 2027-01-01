#ifndef EUAE_CDIMAGE_H
#define EUAE_CDIMAGE_H

/*
 * The CD drive of blkdev-image.c, as seen by akiko.c. Sectors are logical ones,
 * without the 150 of the lead-in.
 */

struct cdimage_toc {
    int    tracks;		/* 0 = no disc */
    int    start[100];		/* start[tracks] is the lead-out */
    uae_u8 data[100];		/* not audio */
};

/* cdimage_status() */
#define CDIMAGE_PLAYING  0x11
#define CDIMAGE_PAUSED   0x12
#define CDIMAGE_FINISHED 0x13
#define CDIMAGE_STOPPED  0x15

extern int  cdimage_media    (void);
extern int  cdimage_id       (void);	/* changes with the disc */
extern void cdimage_get_toc  (struct cdimage_toc *toc);
extern int  cdimage_is_data  (int sector);
extern int  cdimage_read_raw (int sector, uae_u8 *buf);	/* 2352 bytes */
extern int  cdimage_play     (int start, int end);
extern void cdimage_pause    (int on);
extern void cdimage_stop     (void);
extern int  cdimage_status   (void);
extern int  cdimage_position (void);
extern void cdimage_subq     (int sector, uae_u8 *q);	/* 12 bytes, BCD */
extern void cdimage_volume   (int percent);
extern void cdimage_vsync    (void);

/* Adds the music of the CD to the sound of the Amiga */
extern void cdimage_mix (uae_s16 *buffer, int samples, int stereo, int rate);

#endif
