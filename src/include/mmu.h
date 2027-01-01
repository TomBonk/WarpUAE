#ifndef EUAE_MMU_H
#define EUAE_MMU_H

/*
 * MMU of the 68030, 68040 and 68060, see mmu.c
 */

struct mmu_regs {
    uae_u32 tc, urp, srp, itt0, itt1, dtt0, dtt1, mmusr;	/* 68040, 68060 */
    uae_u32 tc30, crp30[2], srp30[2], tt30[2];			/* 68030 */
    uae_u32 mmusr30;
};
extern struct mmu_regs mmu;

/* The access which failed */
struct mmu_fault {
    uaecptr addr;
    uae_u32 data;	/* of a write */
    uae_u32 fslw;	/* the reason for a 68060 */
    int     write, size, code, super;
    uaecptr pc;		/* of the instruction, which starts again */
};
extern struct mmu_fault mmu_fault;

extern int mmu_on;		/* addresses are translated */
extern int mmu_busy;		/* in an instruction which can be started again */
extern int mmu_model;		/* 30, 40, 60 or 0 = the CPU has none */
extern void *mmu_jump[5];	/* for __builtin_longjmp () */

extern uae_u8       *save_mmu    (uae_u32 *len);
extern const uae_u8 *restore_mmu (const uae_u8 *src, uae_u32 len);
extern void          restore_mmu_finish (void);

extern void    mmu_reset  (void);
extern void    mmu_update (void);	/* after a change of the registers */
extern void    mmu_flush  (void);
extern uae_u8 *mmu_code   (uaecptr pc);	/* where the instruction can be read */
extern int     mmu_translate (uaecptr addr, int super, int write, int code, int change, uaecptr *phys, uae_u32 *flags);

/* RTE from the exception of a failed access: the instruction starts again, but it
 * does this access no more. The exception handler has done it or gives the data. */
extern void    mmu_skip_access (uae_u32 data);
extern void    mmu_opcode_done (uaecptr pc);

extern addrbank  mmu_bank;
/* One bank for everything, or the real ones again. Also used by cpu_timing.c. */
extern void      shadow_banks (addrbank *bank);
extern addrbank *mmu_phys_banks[];	/* what mem_banks holds without them */

#endif
