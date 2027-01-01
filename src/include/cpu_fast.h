 /*
  * E-UAE - The portable Amiga emulator
  *
  * Faster interpreter for cpuemu_0.c (68000 to 68040, no prefetch)
  *
  * Included by the generated code behind all other headers. There, a pointer
  * `regs' and the variable `opcode' are always in scope.
  *
  * Indirect calls are the most expensive thing on PPC JITs such as Emu68, and
  * bad on real CPUs. So an opcode goes straight on to the next one instead of
  * returning to the loop, and RAM and ROM are accessed without a function call.
  * No global variables are used here: each would cost the set-up of a pointer
  * at the start of the function in position independent code.
  */
#ifndef EUAE_CPU_FAST_H
#define EUAE_CPU_FAST_H

#ifndef JIT

/* Jump to the label (never expected) if x, which is 0 or 1, is 1. For bdz see
 * NO_DIRECT_ACCESS in newcpu.h. */
# if defined __GNUC__ && (defined __PPC__ || defined __ppc__ || defined POWERPC || defined __POWERPC__)
#  define IF_BIT0(x, label) \
    __asm__ goto ("mtctr %0; bdz- %l1" : : "r" ((uae_u32) (x)) : "ctr" : label)
# else
#  define IF_BIT0(x, label) do { if (__builtin_expect ((x), 0)) goto label; } while (0)
# endif

/* All bits set if the long is negative, in the form of a table index */
# if defined __GNUC__ && (defined __PPC__ || defined __ppc__ || defined POWERPC || defined __POWERPC__)
STATIC_INLINE uae_u32 budget_index (long left)
{
    uae_u32 r;
    /* gcc splits this when it knows more about the operand */
    __asm__ ("rlwinm %0,%1,19,13,13" : "=r" (r) : "r" (left));
    return r;
}
# else
#  define budget_index(left) (((uae_u32)(left) >> 31) * 65536 * sizeof (cpuop_func *))
# endif

/* Ends an opcode which took c cycles by a tail call of the next one, so the
 * stack does not grow. There is no branch here, as a JIT needs a lot of code
 * for one: if an event is due, the index gets into the second part of the table
 * and hits op_exit(). If a special flag is set, optbl points there. */
# define OP_RETURN(c) do { \
    long left_ = regs->cyc.budget - (long) (c); \
    cpuop_func **tbl_ = regs->optbl; \
    regs->cyc.budget = left_; \
    opcode = do_get_mem_word ((uae_u16 *) regs->pc_p); \
    return (**(cpuop_func **) ((char *) tbl_ + (opcode * sizeof (cpuop_func *) + budget_index (left_)))) (opcode, regs); \
} while (0)

/* Branches of the 68k without a branch of ours. An odd distance goes on to the
 * normal code behind the macro, and Bcc.B with one never gets here: see
 * build_cpufunctbl(). */
# ifdef FLAGS_RESULT
#  define FAST_BCC_B(cc) do { \
    uae_u32 taken_ = signmask (ccbit (&regs->ccrflags, cc)); \
    m68k_incpc (regs, 2 + (src & taken_)); \
    OP_RETURN (CYCLE_UNIT / 2 * 8 + (taken_ & (CYCLE_UNIT / 2 * 2))); \
} while (0)
#  define FAST_BCC_W(cc) do { \
    uae_u32 taken_; \
    IF_BIT0 (src & 1, odd); \
    taken_ = signmask (ccbit (&regs->ccrflags, cc)); \
    m68k_incpc (regs, 4 + (((uae_s32) src - 2) & taken_)); \
    OP_RETURN (CYCLE_UNIT / 2 * 12 - (taken_ & (CYCLE_UNIT / 2 * 2))); \
odd:; \
} while (0)
#  define FAST_DBCC(cc) do { \
    uae_u32 count_, run_, taken_; \
    IF_BIT0 (offs & 1, odd); \
    count_ = (uae_u16) src; \
    run_   = ~ccbit (&regs->ccrflags, cc); \
    taken_ = signmask (run_ & (0 - count_)); \
    m68k_dreg (regs, srcreg) = (m68k_dreg (regs, srcreg) & ~0xffff) | ((count_ - (run_ >> 31)) & 0xffff); \
    m68k_incpc (regs, 4 + (((uae_s32) offs - 2) & taken_)); \
    OP_RETURN (CYCLE_UNIT / 2 * 12); \
odd:; \
} while (0)
# else
#  define FAST_BCC_B(cc) do { } while (0)
#  define FAST_BCC_W(cc) do { } while (0)
#  define FAST_DBCC(cc)  do { } while (0)
# endif

# define get_long(a)   fast_get_long (regs, (a))
# define get_word(a)   fast_get_word (regs, (a))
# define get_byte(a)   fast_get_byte (regs, (a))
# define put_long(a,v) fast_put_long (regs, (a), (v))
# define put_word(a,v) fast_put_word (regs, (a), (v))
# define put_byte(a,v) fast_put_byte (regs, (a), (v))

STATIC_INLINE uae_u32 fast_disp_ea_020 (struct regstruct *regs, uae_u32 base, uae_u32 dp)
{
    uae_s32 regd, regw;

    IF_BIT0 ((dp >> 8) & 1, full);
    regd = regs->regs[(dp >> 12) & 15];
    regw = (uae_s32)(uae_s16) regd;
    regd = regw ^ ((regd ^ regw) & (0 - ((dp >> 11) & 1)));	/* .L or .W */
    return base + (uae_s32)(uae_s8) dp + (regd << ((dp >> 9) & 3));
full:
    return get_disp_ea_020 (regs, base, dp);
}
# define get_disp_ea_020(r,b,d) fast_disp_ea_020 (r, b, d)

# define exception3i(o,a,f) stub_exception3i (o, a, f)

/* These follow the arrays' declarations and now mean the pointers in regs */
# define movem_index1 (regs->movem_index1)
# define movem_index2 (regs->movem_index2)
# define movem_next   (regs->movem_next)

#else
# define OP_RETURN(c) return (c)
# define FAST_BCC_B(cc) do { } while (0)
# define FAST_BCC_W(cc) do { } while (0)
# define FAST_DBCC(cc)  do { } while (0)
#endif

#endif
