#ifndef EUAE_CPU_TIMING_H
#define EUAE_CPU_TIMING_H

/* Cycle-exact 68020 and higher, see cpu_timing.c */

extern int  ce_on;			/* memory goes through ce_bank */
extern int  ce_busy;			/* in an instruction whose time is counted */

extern void ce_update   (void);		/* after a change of CPU, settings or MMU */
extern void ce_restart  (void);		/* CPU time = chip set time, prefetch is empty */
extern void ce_cacr     (uae_u32 cacr);	/* new value as it was written */
extern void ce_flush    (int caches);	/* 1 = data, 2 = instructions */
extern void ce_new_bank (unsigned int nr);
extern void ce_begin    (uaecptr pc);	/* the opcode is in regs.pc_p then */
extern void ce_end      (uaecptr pc);
extern void ce_exception_begin (void);	/* interrupts */
extern void ce_exception_end   (void);

/* Time is only right with the speed of the real CPU */
#define cpu_speed() (ce_on ? 0 : currprefs.m68k_speed)

extern void update_68k_cycles (void);	/* newcpu.c */

/* custom.c */
extern void ce_advance   (unsigned long time);
extern void ce_chip_slot (void);
extern void ce_chip_slot_end (int write);

#endif
