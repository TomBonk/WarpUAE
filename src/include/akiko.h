/* Modified for WarpUAE, 2026-12-30. See the git log or CHANGES-WarpUAE. */
#ifndef EUAE_AKIKO_H
#define EUAE_AKIKO_H

extern int cd32_enabled;		/* there is a CD32 extended ROM */
extern addrbank akiko_bank;		/* 0xb80000 */

extern void akiko_reset (void);
extern void akiko_free (void);
extern void akiko_mute (int muted);
extern void rethink_akiko (void);
extern void AKIKO_hsync_handler (void);

extern const uae_u8 *restore_akiko (const uae_u8 *src, uae_u32 len);
extern void          restore_akiko_finish (void);
extern       uae_u8 *save_akiko    (uae_u32 *len, uae_u8 *dstptr);

#endif
