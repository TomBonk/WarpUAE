/* Modified for WarpUAE, 2026-12-29. See the git log or CHANGES-WarpUAE. */
/*
 * E-UAE - The portable Amiga Emulator
 *
 * MC68000 emulation - machine-dependent optimized operations
 *
 * (c) 2004-2007 Richard Drummond
 *
 * Based on code from UAE
 * Copyright 1996 Bernd Schmidt
 */

#ifndef EUAE_MACHDEP_M68KOPS_H
#define EUAE_MACHDEP_M68KOPS_H

#ifndef JIT
/*
 * Plain arithmetic, see m68k.h for the format of the flags. Byte and word
 * operands are moved to the top of the register, so bit 31 is always the sign.
 */
#define FLAGS_RESULT(regs, r)	((regs)->ccrflags.n = (regs)->ccrflags.notz = (r))

#define optflag_testl(regs, val) \
    do { FLAGS_RESULT (regs, (uae_s32)(val)); (regs)->ccrflags.c = (regs)->ccrflags.v = 0; } while (0)
#define optflag_testw(regs, v) optflag_testl(regs, (uae_s16)(v))
#define optflag_testb(regs, v) optflag_testl(regs, (uae_s8)(v))

/* Only Z and N */
#define optflag_znl(regs, v) do { FLAGS_RESULT (regs, (uae_s32)(v)); } while (0)
#define optflag_znw(regs, v) optflag_znl(regs, (uae_s16)(v))
#define optflag_znb(regs, v) optflag_znl(regs, (uae_s8)(v))

#define FLAGS_ADD(regs, res, src, dst, shift) \
    do { \
	uae_u32 s_ = (uae_u32)(src) << (shift), d_ = (uae_u32)(dst) << (shift), v_ = d_ + s_; \
	(regs)->ccrflags.c = (regs)->ccrflags.x = (s_ & d_) | ((s_ | d_) & ~v_); \
	(regs)->ccrflags.v = (s_ ^ v_) & (d_ ^ v_); \
	FLAGS_RESULT (regs, v_); \
	(res) = v_ >> (shift); \
    } while (0)

#define FLAGS_SUB(regs, s_, d_, v_) \
	(regs)->ccrflags.c = (s_ & ~d_) | ((s_ | ~d_) & v_); \
	(regs)->ccrflags.v = (d_ ^ s_) & (d_ ^ v_); \
	FLAGS_RESULT (regs, v_)

#define FLAGS_SUBX(regs, res, src, dst, shift) \
    do { \
	uae_u32 s_ = (uae_u32)(src) << (shift), d_ = (uae_u32)(dst) << (shift), v_ = d_ - s_; \
	FLAGS_SUB (regs, s_, d_, v_); \
	COPY_CARRY (&(regs)->ccrflags); \
	(res) = v_ >> (shift); \
    } while (0)

#define FLAGS_CMP(regs, src, dst, shift) \
    do { \
	uae_u32 s_ = (uae_u32)(src) << (shift), d_ = (uae_u32)(dst) << (shift), v_ = d_ - s_; \
	FLAGS_SUB (regs, s_, d_, v_); \
    } while (0)

#define optflag_addl(regs, v, s, d) FLAGS_ADD (regs, v, s, d, 0)
#define optflag_addw(regs, v, s, d) FLAGS_ADD (regs, v, s, d, 16)
#define optflag_addb(regs, v, s, d) FLAGS_ADD (regs, v, s, d, 24)
#define optflag_subl(regs, v, s, d) FLAGS_SUBX (regs, v, s, d, 0)
#define optflag_subw(regs, v, s, d) FLAGS_SUBX (regs, v, s, d, 16)
#define optflag_subb(regs, v, s, d) FLAGS_SUBX (regs, v, s, d, 24)
#define optflag_cmpl(regs, s, d)    FLAGS_CMP (regs, s, d, 0)
#define optflag_cmpw(regs, s, d)    FLAGS_CMP (regs, s, d, 16)
#define optflag_cmpb(regs, s, d)    FLAGS_CMP (regs, s, d, 24)

#else /* JIT */

/*
 * Optimized code which uses the host CPU's condition flags to evaluate
 * 68K CCR flags for certain operations.
 *
 * These are used by various opcode handlers when
 * gencpu has been built with OPTIMIZED_FLAGS defined
 */
/* GCC 2.95 doesn't understand the XER register */
#if __GNUC__ - 1 > 1
# define DEP_XER ,"xer"
#else
# define DEP_XER
#endif

/*
 * Test operations
 *
 * Evaluate operand and set Z and N flags. Always clear C and V.
 */
#ifdef _ARCH_PWR4
#define optflag_testl(regs, v) 				\
    do { 						\
	uae_u32 tmp; 					\
	asm (						\
		"cmpi cr0, %2, 0	\n\t" 		\
		"mfocrf %1,0x80		\n\t" 		\
		"rlwinm %0, %1, 0, 0, 3 \n\t" 		\
							\
		: "=r" ((regs)->ccrflags.cznv),		\
		  "=r" (tmp)				\
		:  "r" (v)				\
		: "cr0"					\
	);						\
    } while (0)
#else
#define optflag_testl(regs, v) 				\
    do { 						\
	uae_u32 tmp; 					\
	asm (						\
		"cmpi cr0, %2, 0	\n\t" 		\
		"mfcr %1		\n\t" 		\
		"rlwinm %0, %1, 0, 0, 3 \n\t" 		\
							\
		: "=r" ((regs)->ccrflags.cznv),		\
		  "=r" (tmp)				\
		:  "r" (v)				\
		: "cr0"					\
	);						\
    } while (0)
#endif

#define optflag_testw(regs, v) optflag_testl(regs, (uae_s32)(v))
#define optflag_testb(regs, v) optflag_testl(regs, (uae_s32)(v))

/*
 * Add operations
 *
 * Perform v = s + d and set ZNCV accordingly
 */
#ifdef _ARCH_PWR4
#define optflag_addl(regs, v, s, d)			\
    do {						\
	uae_s32 tmp; 					\
	asm (						\
		"addco. %2, %3, %4	\n\t"		\
		"mfxer %1		\n\t"		\
		"mfocrf %0,0x80		\n\t"		\
		"rlwimi %0,%1,24,8,11	\n\t"		\
							\
		: "=r" ((regs)->ccrflags.cznv),		\
		  "=r" (tmp),				\
		  "=r" (v)				\
		: "r" (s), "r" (d)			\
		: "cr0"					\
	);						\
	COPY_CARRY(&(regs)->ccrflags);			\
    } while (0)
#else
#define optflag_addl(regs, v, s, d)			\
    do {						\
	uae_u32 xer_;					\
	asm (						\
		"addco. %2, %3, %4	\n\t"		\
		"mfxer  %1		\n\t"		\
		"mfcr   %0		\n\t"		\
		"rlwimi %0,%1,24,8,11	\n\t"		\
							\
		: "=r" ((regs)->ccrflags.cznv),		\
		  "=r" (xer_),				\
		  "=r" (v)				\
		: "r" (s), "r" (d)			\
		: "cr0"  DEP_XER			\
	);						\
	COPY_CARRY(&(regs)->ccrflags);			\
    } while (0)
#endif

#define optflag_addw(regs, v, s, d) do { optflag_addl(regs, (v), (s) << 16, (d) << 16); v = v >> 16; } while (0)
#define optflag_addb(regs, v, s, d) do { optflag_addl(regs, (v), (s) << 24, (d) << 24); v = v >> 24; } while (0)

/*
 * Subtraction operations
 *
 * Perform v = d - s and set ZNCV accordingly
 */
#ifdef _ARCH_PWR4
#define optflag_subl(regs, v, s, d)			\
    do {						\
	uae_s32 tmp; 					\
	asm (						\
		"subfco. %2, %3, %4	\n\t"		\
		"mfxer %1		\n\t"		\
		"mfocrf %0,0x80		\n\t"		\
		"rlwimi %0,%1,24,8,11	\n\t"		\
		"xoris  %0,%0,32	\n\t"		\
							\
		: "=r" ((regs)->ccrflags.cznv),		\
		  "=r" (tmp),				\
		  "=r" (v)				\
		:  "r" (s),				\
		   "r" (d)				\
		: "cr0"					\
	);						\
	COPY_CARRY(&(regs)->ccrflags);			\
    } while (0)
#else
#define optflag_subl(regs, v, s, d)			\
    do {						\
	uae_u32 xer_;					\
	asm (						\
		"subfco. %2, %3, %4	\n\t"		\
		"mfxer  %1		\n\t"		\
		"mfcr   %0		\n\t"		\
		"rlwimi %0,%1,24,8,11	\n\t"		\
		"xoris  %0,%0,32	\n\t"		\
							\
		: "=r" ((regs)->ccrflags.cznv),		\
		  "=r" (xer_),				\
		  "=r" (v)				\
		:  "r" (s),				\
		   "r" (d)				\
		: "cr0"  DEP_XER			\
	);						\
	COPY_CARRY(&(regs)->ccrflags);			\
    } while (0)
#endif

#define optflag_subw(regs, v, s, d) do { optflag_subl(regs, v, (s) << 16, (d) << 16); v = v >> 16; } while (0)
#define optflag_subb(regs, v, s, d) do { optflag_subl(regs, v, (s) << 24, (d) << 24); v = v >> 24; } while (0)

#ifdef _ARCH_PWR4
#define optflag_cmpl(regs, s, d) 			\
    do { 						\
	uae_s32 tmp; 					\
	asm (						\
		"subfco. %1, %2, %3	\n\t"		\
		"mfxer %1		\n\t"		\
		"mfocrf %0,0x80		\n\t"		\
		"rlwimi %0,%1,24,8,11	\n\t"		\
		"xoris  %0,%0,32	\n\t"		\
							\
		: "=r" ((regs)->ccrflags.cznv),		\
		  "=r" (tmp)				\
		:  "r" (s),				\
		   "r" (d) 				\
		: "cr0"					\
	);						\
    } while (0)
#else
#define optflag_cmpl(regs, s, d) 			\
    do { 						\
	uae_s32 tmp; 					\
	asm (						\
		"subfco. %1, %2, %3	\n\t"		\
		"mfxer  %1		\n\t"		\
		"mfcr   %0		\n\t"		\
		"rlwimi %0,%1,24,8,11	\n\t"		\
		"xoris  %0,%0,32	\n\t"		\
							\
		: "=r" ((regs)->ccrflags.cznv),		\
		  "=r" (tmp)				\
		:  "r" (s),				\
		   "r" (d) 				\
		: "cr0"  DEP_XER			\
	);						\
    } while (0)
#endif

#define optflag_cmpw(regs, s, d) optflag_cmpl(regs, (s) << 16, (d) << 16)
#define optflag_cmpb(regs, s, d) optflag_cmpl(regs, (s) << 24, (d) << 24)

/* Set Z and N only */
#define optflag_znl(regs, v) \
    do { \
	uae_u32 oldcznv_ = GET_CZNV (&(regs)->ccrflags) & ~(FLAGVAL_Z | FLAGVAL_N); \
	optflag_testl (regs, v); \
	IOR_CZNV (&(regs)->ccrflags, oldcznv_); \
    } while (0)
#define optflag_znw(regs, v) optflag_znl(regs, (uae_s32)(uae_s16)(v))
#define optflag_znb(regs, v) optflag_znl(regs, (uae_s32)(uae_s8)(v))

#endif /* JIT */

#endif /* EUAE_MACHDEP_M68KOPS_H */
