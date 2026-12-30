#ifndef EUAE_CDTV_H
#define EUAE_CDTV_H

extern int cdtv_enabled;

extern void cdtv_reset (void);
extern void cdtv_battram_vsync (int now);	/* cia.c */
extern void rethink_cdtv (void);
extern void CDTV_hsync_handler (void);

/* for expansion.c */
extern void cdtv_autoconfig (void (*write) (uaecptr, uae_u32));
extern void cdtv_map (int bank, const uae_u8 *memory);

extern uae_u8       *save_cdtv    (uae_u32 *len);
extern const uae_u8 *restore_cdtv (const uae_u8 *src);
extern void          restore_cdtv_finish (void);

#endif
