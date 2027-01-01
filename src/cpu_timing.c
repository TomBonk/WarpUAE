/*
 * E-UAE - The portable Amiga emulator
 *
 * Time of the instructions of a 68020 and higher
 *
 * The opcodes are the normal ones of cpuemu_0.c. As with the MMU, all memory banks
 * are replaced, so each access of an instruction gets here and can be put at its
 * place in time. There are two units which work at the same time:
 *
 * - the sequencer: executes instructions. The tables of the MC68030 User's Manual
 *   give a head, a tail and a number of clocks for each effective address and each
 *   operation. The head of an instruction may overlap the tail of the one before.
 * - the bus controller: one bus cycle at a time, for data and for instructions,
 *   which are fetched ahead through the cache. A bus cycle to chip RAM and custom
 *   registers has to wait for a slot which the DMA channels do not use.
 *
 * The MC68020 User's Manual has other tables: a best case, where all that can overlap
 * does, and a cache case without any overlap. The difference is used as the head.
 * A bus cycle takes 3 clocks and not 2. See describe_20 ().
 *
 * 68040 and 68060 only have an approximation: their caches, the clocks of each kind
 * of instruction, for the 68060 also its second pipeline and the branch cache.
 */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "events.h"
#include "memory.h"
#include "custom.h"
#include "newcpu.h"
#include "mmu.h"
#include "cpu_timing.h"

int ce_on, ce_busy;

static int model;			/* 20, 30, 40, 60 */
static int clk;				/* length of a clock, in units of CYCLE_UNIT */
static int bus_clocks;			/* of a bus cycle without wait states */

typedef unsigned long when;		/* as get_cycles () */
#define LATER(a, b) ((long) ((a) - (b)) > 0)

/***************************************************************************
 * Clocks of the opcodes
 */

struct timing {
    uae_u8 eh, et, ec;		/* effective address: head, tail, clocks */
    uae_u8 oh, ot, oc;		/* the operation */
    uae_u8 pre, period, post;	/* before its first access, between the starts of two
				 * accesses, after the last one */
    uae_u8 len;			/* bytes, without those of full extension words */
    uae_u8 brief;		/* where an extension word may be, or 0 */
    uae_u8 flags;
    uae_u8 dyn;
};
#define T_EAREAD  1		/* the operand is read by the effective address */
#define T_BRANCH  2
#define T_SIMPLE  4		/* 68060: may run in the second pipeline */
#define T_MEMORY  8		/* ... and uses memory */

enum { DYN_NONE, DYN_BCC, DYN_DBCC, DYN_MOVEML, DYN_MOVELM, DYN_FPU, DYN_BF, DYN_DIVMUL };

#define MAX_TIMINGS 1024
static struct timing  timings[MAX_TIMINGS];
static int            timing_count;
static uae_u16       *timing_of;	/* for each opcode */

struct hte { uae_u8 h, t, c; };

/* The order is that of amodes: Dreg, Areg, Aind, Aipi, Apdi, Ad16, Ad8r, absw, absl,
 * PC16, PC8r, imm */
static const struct hte fea[12] = {
    {0,0,0},{0,0,0},{1,1,3},{0,1,3},{2,2,4},{2,2,4},{4,2,6},{2,2,4},{1,0,4},{2,2,4},{4,2,6},{2,0,2}
};
static const struct hte cea[12] = {
    {0,0,0},{0,0,0},{2,0,2},{0,0,2},{2,0,2},{2,0,2},{4,0,4},{2,0,2},{4,0,4},{2,0,2},{4,0,4},{0,0,0}
};
static const struct hte fiea[2][12] = {{
    {2,0,2},{2,0,2},{1,1,3},{2,1,5},{2,2,4},{2,0,4},{6,2,8},{4,2,6},{3,0,6},{2,0,4},{6,2,8},{0,0,0}
}, {
    {4,0,4},{4,0,4},{1,0,4},{4,1,7},{2,0,4},{4,0,6},{8,2,10},{6,2,8},{5,0,8},{4,0,6},{8,2,10},{0,0,0}
}};
static const struct hte jea[12] = {
    {0,0,0},{0,0,0},{2,0,2},{0,0,0},{0,0,0},{4,0,4},{4,0,4},{2,0,2},{2,0,2},{4,0,4},{4,0,4},{0,0,0}
};
/* MOVE to memory: from a register, from anything else */
static const struct hte move_reg[12] = {
    {2,0,2},{2,0,2},{0,1,3},{0,1,3},{0,2,4},{2,0,4},{4,0,6},{2,0,4},{0,0,6},{0,0,0},{0,0,0},{0,0,0}
};
static const struct hte move_ea[12] = {
    {0,0,2},{0,0,2},{2,0,4},{2,0,4},{2,0,4},{2,0,4},{4,0,6},{2,0,4},{2,0,6},{0,0,0},{0,0,0},{0,0,0}
};

static int mode_nr (int mode)
{
    switch (mode) {
	case Dreg: return 0;
	case Areg: return 1;
	case Aind: return 2;
	case Aipi: return 3;
	case Apdi: return 4;
	case Ad16: return 5;
	case Ad8r: return 6;
	case absw: return 7;
	case absl: return 8;
	case PC16: return 9;
	case PC8r: return 10;
	default:   return 11;
    }
}

static int is_mem (int mode)
{
    int n = mode_nr (mode);
    return n >= 2 && n <= 10;
}

static int mode_len (int mode, int size)
{
    switch (mode) {
	case Ad16: case Ad8r: case absw: case PC16: case PC8r: case imm0: case imm1: return 2;
	case absl: case imm2: return 4;
	case imm: return size == sz_long ? 4 : 2;
    }
    return 0;
}

#define OP(h, t, c)       do { i.oh = h; i.ot = t; i.oc = c; } while (0)
#define ACC(p, per, post_) do { i.pre = p; i.period = per; i.post = post_; } while (0)
#define EA(table, m)      do { const struct hte *e_ = &(table)[mode_nr (m)]; i.eh = e_->h; i.et = e_->t; i.ec = e_->c; } while (0)

/* An operation on a register, or on memory after it was read */
#define ALU(m, h, t, c, hm, tm, cm) do { \
    if (is_mem (m)) { EA (fea, m); i.flags |= T_EAREAD; OP (hm, tm, cm); } else OP (h, t, c); \
} while (0)

static void describe (unsigned int op, struct timing *result)
{
    const struct instr *in = &table68k[op];
    struct timing i;
    int s = in->smode, d = in->dmode, l = in->size == sz_long, words = 0;
    int immediate = s == imm || s == imm0 || s == imm1 || s == imm2;

    memset (&i, 0, sizeof i);
    i.flags = T_SIMPLE;
    if (!in->suse) s = am_unknown;
    if (!in->duse) d = am_unknown;
    if (!in->suse) immediate = 0;

    switch (in->mnemo) {
	case i_OR: case i_AND: case i_EOR: case i_SUB: case i_ADD: case i_CMP:
	    if (s == immi)
		ALU (d, 2,0,2, 0,1,3);
	    else if (immediate && is_mem (d)) {
		EA (fiea[l], d);
		i.flags |= T_EAREAD;
		if (in->mnemo == i_CMP) OP (0,0,2); else OP (0,1,3);
	    } else if (immediate) {
		EA (fiea[l], Dreg);
		OP (0,0,0);
	    } else if (is_mem (d))
		ALU (d, 2,0,2, 0,1,3);
	    else
		ALU (s, 2,0,2, 0,0,2);
	    break;
	case i_ADDA: case i_SUBA: case i_CMPA:
	    if (s == immi)
		OP (2,0,2);
	    else if (immediate) {
		EA (fiea[l], Dreg);
		OP (0,0, in->mnemo == i_CMPA || !l ? 2 : 0);
	    } else if (in->mnemo == i_CMPA || !l)
		ALU (s, 4,0,4, 0,0,4);
	    else
		ALU (s, 2,0,2, 0,0,2);
	    break;
	case i_MOVE: case i_MOVEA:
	    if (is_mem (s)) {
		EA (fea, s);
		i.flags |= T_EAREAD;
	    } else if (immediate) {
		i.eh = i.ec = l ? 4 : 2;
	    }
	    {
		const struct hte *e = is_mem (s) || immediate ? &move_ea[mode_nr (d)] : &move_reg[mode_nr (d)];
		if (immediate && !is_mem (d))
		    OP (0,0,0);
		else
		    OP (e->h, e->t, e->c);
	    }
	    break;
	case i_ORSR: case i_ANDSR: case i_EORSR:
	    OP (4,0, in->size == sz_word ? 14 : 14); i.flags = 0; words = 1; break;
	case i_BTST:
	    if (is_mem (d)) { if (immediate) { EA (fiea[0], d); } else EA (fea, d); i.flags |= T_EAREAD; OP (0,0,4); }
	    else OP (4,0,4);
	    break;
	case i_BCHG: case i_BCLR: case i_BSET:
	    if (is_mem (d)) { if (immediate) { EA (fiea[0], d); } else EA (fea, d); i.flags |= T_EAREAD; OP (0,0,6); ACC (4,0,0); }
	    else OP (6,0,6);
	    break;
	case i_NEG: case i_NEGX: case i_NOT: ALU (s, 2,0,2, 0,1,3); break;
	case i_NBCD:
	    if (is_mem (s)) { EA (fea, s); i.flags |= T_EAREAD; OP (0,1,6); } else OP (0,0,6);
	    break;
	case i_CLR:
	    if (is_mem (s)) { EA (cea, s); OP (0,1,3); } else OP (2,0,2);
	    break;
	case i_TST: ALU (s, 0,0,2, 0,0,2); break;
	case i_TAS:
	    if (is_mem (s)) { EA (cea, s); OP (3,0,12); ACC (3,5,2); } else OP (4,0,4);
	    i.flags &= ~T_SIMPLE;
	    break;
	case i_ADDX: case i_SUBX:
	    if (is_mem (d)) { OP (2,1,9); ACC (2,2,0); } else OP (2,0,2);
	    break;
	case i_ABCD: case i_SBCD:
	    if (is_mem (d)) { OP (2,1,13); ACC (2,3,0); } else OP (0,0,4);
	    break;
	case i_CMPM: OP (0,0,8); ACC (1,3,2); break;
	case i_SWAP: case i_EXT: case i_EXG: OP (4,0,4); break;
	case i_LEA: EA (cea, s); OP (2,0,2); break;
	case i_PEA: EA (cea, s); OP (0,2,4); break;
	case i_LINK: OP (l ? 2 : 0, 0, l ? 6 : 4); ACC (2,0,0); words = 0; break;
	case i_UNLK: OP (0,0,5); ACC (1,0,2); break;
	case i_NOP: OP (0,0,2); i.flags = 0; break;
	case i_MVR2USP: case i_MVUSP2R: OP (4,0,4); i.flags = 0; break;
	case i_MVSR2:
	    if (is_mem (s)) { EA (cea, s); OP (2,0,4); ACC (2,0,0); } else OP (2,0,4);
	    i.flags = 0;
	    break;
	case i_MV2SR: ALU (s, in->size == sz_byte ? 4 : 8, 0, in->size == sz_byte ? 4 : 8, 0,0, in->size == sz_byte ? 4 : 8); i.flags &= T_EAREAD; break;
	case i_MOVEC2: case i_MOVE2C: OP (6,0, in->mnemo == i_MOVEC2 ? 6 : 6); i.flags = 0; words = 1; break;

	case i_ASL: OP (s == immi ? 2 : 4, 0, s == immi ? 6 : 8); break;
	case i_ASR: case i_LSL: case i_LSR: OP (s == immi ? 4 : 6, 0, s == immi ? 4 : 6); break;
	case i_ROL: case i_ROR: OP (s == immi ? 4 : 6, 0, s == immi ? 6 : 8); break;
	case i_ROXL: case i_ROXR: OP (10,0,12); break;
	case i_ASRW: case i_ASLW: case i_LSRW: case i_LSLW: case i_ROLW: case i_RORW: case i_ROXLW: case i_ROXRW:
	    EA (fea, s); i.flags |= T_EAREAD;
	    OP (0,0, in->mnemo == i_ASLW || in->mnemo == i_ROLW || in->mnemo == i_RORW ? 6 : 4);
	    break;

	case i_MULU: case i_MULS: ALU (s, 2,0,28, 2,0,28); if (immediate) i.eh = i.ec = 2; i.dyn = DYN_DIVMUL; break;
	case i_DIVU: ALU (s, 2,0,44, 0,0,44); if (immediate) i.eh = i.ec = 2; i.dyn = DYN_DIVMUL; break;
	case i_DIVS: ALU (s, 2,0,56, 0,0,56); if (immediate) i.eh = i.ec = 2; i.dyn = DYN_DIVMUL; break;
	case i_MULL: ALU (d, 4,0,46, 4,0,44); i.dyn = DYN_DIVMUL; break;
	case i_DIVL: ALU (d, 4,0,80, 2,0,78); i.dyn = DYN_DIVMUL; break;

	case i_Bcc: OP (6,0,6); i.flags = T_BRANCH; i.dyn = DYN_BCC; break;
	case i_DBcc: OP (6,0,6); i.flags = T_BRANCH; i.dyn = DYN_DBCC; break;
	case i_BSR: OP (2,0,6); ACC (2,0,2); i.flags = T_BRANCH; break;
	case i_JMP: EA (jea, s); OP (4,0,4); i.flags = T_BRANCH; break;
	case i_JSR: EA (jea, s); OP (0,0,4); ACC (0,0,2); i.flags = T_BRANCH; break;
	case i_RTS: OP (1,0,9); ACC (1,0,6); i.flags = T_BRANCH; break;
	case i_RTD: OP (2,0,10); ACC (2,0,6); i.flags = T_BRANCH; break;
	case i_RTR: OP (1,0,12); ACC (1,3,6); i.flags = T_BRANCH; break;
	case i_RTE: OP (1,0,18); ACC (1,3,9); i.flags = T_BRANCH; break;
	case i_TRAP: OP (0,0,18); ACC (4,2,4); i.flags = T_BRANCH; break;
	case i_STOP: OP (0,0,8); i.flags = 0; break;
	case i_RESET: OP (0,0,250); i.flags = 0; break;
	case i_Scc:
	    if (is_mem (s)) { EA (cea, s); OP (0,1,5); } else OP (4,0,4);
	    break;
	case i_TRAPV: case i_TRAPcc: OP (2,0,4); ACC (4,2,4); break;
	case i_CHK: ALU (s, 8,0,8, 0,0,8); break;
	case i_CHK2: EA (fea, d); i.flags |= T_EAREAD; OP (2,0,18); ACC (2,2,10); break;

	case i_MVMEL: EA (cea, d); OP (2,0,8); ACC (4,4,2); i.dyn = DYN_MOVEML; i.flags = 0; break;
	case i_MVMLE: EA (cea, d); OP (2,0,4); ACC (4,0,0); i.dyn = DYN_MOVELM; i.flags = 0; break;
	case i_MVPRM: OP (4,0, l ? 17 : 10); ACC (4,4,0); break;
	case i_MVPMR: OP (2,0, l ? 18 : 10); ACC (2,4,2); break;
	case i_MOVES: EA (cea, d); OP (7,0,7); ACC (5,0,0); i.flags = 0; break;
	case i_CAS: EA (cea, d); OP (1,0,13); ACC (1,6,2); i.flags = 0; break;
	case i_CAS2: OP (2,0,24); ACC (6,4,2); i.flags = 0; break;
	case i_PACK: if (is_mem (d)) { OP (2,1,11); ACC (2,3,0); } else OP (6,0,6); break;
	case i_UNPK: if (is_mem (d)) { OP (2,1,11); ACC (2,3,0); } else OP (8,0,8); break;
	case i_BFTST: case i_BFEXTU: case i_BFCHG: case i_BFEXTS: case i_BFCLR: case i_BFFFO: case i_BFSET: case i_BFINS:
	    if (is_mem (d)) {
		EA (cea, d);
		switch (in->mnemo) {
		    case i_BFTST:  OP (6,0,10); ACC (4,0,4); break;
		    case i_BFEXTU: case i_BFEXTS: OP (6,0,10); ACC (4,0,4); break;
		    case i_BFFFO:  OP (6,0,20); ACC (4,0,14); break;
		    case i_BFINS:  OP (6,0,12); ACC (4,6,0); break;
		    default:       OP (6,0,14); ACC (4,8,0); break;
		}
		i.dyn = DYN_BF;
	    } else
		switch (in->mnemo) {
		    case i_BFTST: OP (2,0,6); break;
		    case i_BFFFO: OP (2,0,18); break;
		    case i_BFINS: OP (2,0,10); break;
		    default:      OP (2,0,8); break;
		}
	    i.flags = 0;
	    break;
	case i_FPP: case i_FDBcc: case i_FScc: case i_FTRAPcc: case i_FBcc: case i_FSAVE: case i_FRESTORE:
	    OP (0,0,16); ACC (4,0,4); i.flags = in->mnemo == i_FBcc || in->mnemo == i_FDBcc ? T_BRANCH : 0;
	    i.dyn = DYN_FPU;
	    break;
	case i_MOVE16: OP (0,0,4); ACC (0,0,0); i.flags = 0; break;
	default: OP (0,0,8); ACC (4,2,4); i.flags = 0; break;
    }

    /* A single write at the end, if nothing else was said */
    if (i.pre == 0 && i.period == 0 && i.post == 0)
	i.pre = i.oc >= 2 ? i.oc - 2 : 0;

    if (is_mem (s) || is_mem (d))
	i.flags |= T_MEMORY;
    if (in->mnemo == i_Bcc || in->mnemo == i_BSR)
	i.len = 2 + ((op & 0xff) == 0 ? 2 : (op & 0xff) == 0xff ? 4 : 0);
    else {
	int sl = in->suse ? mode_len (in->smode, in->size) : 0;
	i.len = 2 + sl + (in->duse ? mode_len (in->dmode, in->size) : 0);
	if (in->suse && (in->smode == Ad8r || in->smode == PC8r))
	    i.brief = 2;
	else if (in->duse && (in->dmode == Ad8r || in->dmode == PC8r))
	    i.brief = 2 + sl;
	i.len += 2 * words * !sl;
    }
    *result = i;
}

/*
 * Where the 68020 differs. The clocks of an operation which ends with a write are one
 * less than in the manual, as the longer bus cycle is added when it happens.
 */
static void describe_20 (unsigned int op, struct timing *result)
{
    const struct instr *in = &table68k[op];
    struct timing i;
    int l = in->size == sz_long;
    int m1 = in->suse && is_mem (in->smode), m2 = in->duse && is_mem (in->dmode);
    int quick = in->suse && in->smode == immi;
    int immediate = in->suse && in->smode >= imm && in->smode <= imm2;

    describe (op, &i);
    switch (in->mnemo) {
	case i_OR: case i_AND: case i_EOR: case i_SUB: case i_ADD: case i_CMP: case i_MOVE: case i_MOVEA:
	    if (immediate && !m2)
		OP (2,0,2);
	    else if (in->mnemo == i_MOVE && m1 && m2) {
		/* (An) to (An) takes 7 clocks */
		i.pre = i.oc >= 4 ? i.oc - 4 : 0;
		i.oc -= 2;
	    }
	    break;
	case i_ADDA: case i_SUBA: if (!m1) OP (2,0,2); else OP (0,0,2); break;
	case i_CMPA: if (immediate) OP (3,0,4); break;
	case i_EXG: case i_MVR2USP: case i_MVUSP2R: OP (2,0,2); break;
	case i_SWAP: case i_EXT: OP (3,0,4); break;
	case i_MOVE2C: OP (3,0,12); break;
	case i_MOVEC2: OP (3,0,6); break;
	case i_ORSR: case i_ANDSR: case i_EORSR: OP (3,0,12); break;
	case i_ASL: case i_ROL: case i_ROR: OP (3,0,8); break;
	case i_ASR: OP (3,0,6); break;
	case i_LSL: case i_LSR: OP (3,0, quick ? 4 : 6); break;
	case i_ROXL: case i_ROXR: OP (3,0,12); break;
	case i_ASLW: OP (0,0,5); ACC (3,0,0); break;
	case i_BTST: if (!m2) OP (3,0,4); break;
	case i_BCHG: case i_BCLR: case i_BSET: if (m2) { OP (0,0,3); ACC (1,0,0); } else OP (3,0,4); break;
	case i_NBCD: if (m1) { OP (0,0,5); ACC (3,0,0); } break;
	case i_ADDX: case i_SUBX: if (m2) OP (2,0,11); break;
	case i_ABCD: case i_SBCD: if (m2) OP (2,0,15); break;
	case i_CMPM: OP (1,0,9); break;
	case i_MULU: case i_MULS: OP (2,0,27); break;
	case i_MULL: OP (2,0,43); break;
	case i_DIVU: OP (2,0,44); break;
	case i_DIVS: OP (2,0,56); break;
	case i_DIVL: OP (2,0,78); break;
	case i_Bcc: case i_DBcc: OP (3,0,6); break;
	case i_JMP: OP (3,0,4); break;
	case i_JSR: OP (2,0,5); break;
	case i_BSR: OP (2,0,7); break;
	case i_RTS: OP (1,0,10); break;
	case i_RTD: OP (1,0,10); ACC (1,0,6); break;
	case i_RTR: OP (1,0,14); break;
	case i_TRAP: OP (0,0,20); break;
	case i_RESET: OP (0,0,250); break;
	case i_LEA: OP (0,0,2); break;
	case i_LINK: OP (2,0, l ? 6 : 5); break;
	case i_UNLK: OP (1,0,6); break;
	case i_Scc: if (!m1) OP (3,0,4); break;
	case i_TAS: if (!m1) OP (3,0,4); else OP (0,0,12); break;
	case i_TRAPV: case i_TRAPcc: OP (3,0,4); break;
	case i_CHK: OP (0,0,8); break;
	case i_MVMEL: OP (0,0,8); break;
	case i_MVMLE: OP (0,0,4); break;
	case i_MVPRM: OP (3,0, l ? 16 : 10); break;
	case i_MVPMR: OP (2,0, l ? 18 : 12); break;
	case i_CAS: OP (0,0,15); break;
	case i_CAS2: OP (2,0,25); break;
	case i_PACK: case i_UNPK: if (m2) OP (2,0,12); else OP (3,0, in->mnemo == i_PACK ? 6 : 8); break;
	case i_BFTST: if (m2) OP (0,0,11); else OP (3,0,6); break;
	case i_BFEXTU: case i_BFEXTS: if (m2) OP (0,0,13); else OP (3,0,8); break;
	case i_BFFFO: if (m2) OP (0,0,24); else OP (3,0,18); break;
	case i_BFINS: if (m2) OP (0,0,13); else OP (3,0,10); break;
	case i_BFCHG: case i_BFCLR: case i_BFSET: if (m2) OP (0,0,15); else OP (3,0,12); break;
    }
    if (in->mnemo == i_MOVE && m1 && m2)
	;
    else if (i.pre + 2 >= i.oc || (i.period == 0 && i.post == 0))
	i.pre = i.oc >= 2 ? i.oc - 2 : 0;
    *result = i;
}

/* 68040 and 68060: how long an instruction holds the pipeline when all is cached */
static void describe_fast (unsigned int op, struct timing *result)
{
    const struct instr *in = &table68k[op];
    struct timing i;
    int is60 = model == 60, c = 1, l = in->size == sz_long;
    int m1 = in->suse ? in->smode : am_unknown, m2 = in->duse ? in->dmode : am_unknown;

    describe (op, &i);
    i.eh = i.et = i.ec = i.oh = i.ot = i.pre = i.period = i.post = 0;
    switch (in->mnemo) {
	case i_MULU: case i_MULS: c = is60 ? 2 : 14; break;
	case i_MULL: c = is60 ? 2 : 20; break;
	case i_DIVU: case i_DIVS: c = is60 ? 22 : 27; break;
	case i_DIVL: c = is60 ? 38 : 44; break;
	case i_ASL: case i_ASR: case i_LSL: case i_LSR: case i_ROL: case i_ROR:
	    c = is60 ? 1 : in->smode == immi ? 2 : 3; break;
	case i_ROXL: case i_ROXR: c = is60 ? 1 : 4; break;
	case i_BTST: case i_BCHG: case i_BCLR: case i_BSET: c = is60 ? 1 : 3; break;
	case i_ADDX: case i_SUBX: case i_CMPM: c = is_mem (m2) ? 3 : 1; break;
	case i_ABCD: case i_SBCD: case i_NBCD: c = 3; break;
	case i_EXG: c = is60 ? 1 : 1; break;
	case i_Scc: c = is60 ? 1 : 2; break;
	case i_Bcc: case i_DBcc: c = is60 ? 0 : 2; break;
	case i_BSR: case i_JSR: case i_JMP: c = is60 ? 1 : 3; break;
	case i_RTS: case i_RTD: c = is60 ? 7 : 5; break;
	case i_RTR: case i_RTE: c = is60 ? 17 : 13; break;
	case i_LINK: case i_UNLK: c = 2; break;
	case i_MVMEL: case i_MVMLE: c = is60 ? 0 : 1; break;
	case i_BFTST: case i_BFEXTU: case i_BFCHG: case i_BFEXTS: case i_BFCLR: case i_BFFFO: case i_BFSET: case i_BFINS:
	    c = is60 ? 7 : is_mem (m2) ? 9 : 6; break;
	case i_TAS: case i_CAS: case i_CAS2: c = is60 ? 17 : 20; break;
	case i_TRAP: c = is60 ? 15 : 16; break;
	case i_MOVEC2: case i_MOVE2C: c = is60 ? 11 : 7; break;
	case i_ORSR: case i_ANDSR: case i_EORSR: case i_MV2SR: c = is60 ? 9 : 9; break;
	case i_NOP: c = is60 ? 9 : 8; break;
	case i_CINVL: case i_CINVP: case i_CINVA: case i_CPUSHL: case i_CPUSHP: case i_CPUSHA: c = 16; break;
	case i_MOVE16: c = is60 ? 18 : 10; break;
	case i_FPP: c = is60 ? 3 : 3; break;
    }
    (void) l;
    if (m1 == Ad8r || m1 == PC8r || m2 == Ad8r || m2 == PC8r)
	c += is60 ? 0 : 2;
    i.oc = c;
    *result = i;
}

static void build_timings (void)
{
    unsigned int op;
    int n;

    if (!timing_of)
	timing_of = malloc (65536 * sizeof *timing_of);
    timing_count = 0;
    for (op = 0; op < 65536; op++) {
	struct timing t;

	if (model >= 40)
	    describe_fast (op, &t);
	else if (model == 20)
	    describe_20 (op, &t);
	else
	    describe (op, &t);
	/* the same as one of the last opcodes, mostly */
	for (n = timing_count - 1; n >= 0; n--)
	    if (!memcmp (&timings[n], &t, sizeof t))
		break;
	if (n < 0) {
	    if (timing_count == MAX_TIMINGS) {
		write_log ("cpu_timing.c: too many timings\n");
		n = 0;
	    } else {
		n = timing_count++;
		timings[n] = t;
	    }
	}
	timing_of[op] = n;
    }
}

/***************************************************************************
 * Memory
 */

enum { BUS_FAST32, BUS_FAST16, BUS_CHIP32, BUS_CHIP16, BUS_CIA };
static uae_u8 bus_type[MEMORY_BANKS];

#define phys_bank(a) (*mmu_phys_banks[bankindex (a)])

#ifdef CD32
extern int cd32_enabled;
extern addrbank kickmem_bank;
#endif
extern addrbank bogomem_bank, custom_bank, cia_bank, clock_bank;

void ce_new_bank (unsigned int nr)
{
    const addrbank *b = mmu_phys_banks[nr];
    int aga = (currprefs.chipset_mask & CSMASK_AGA) != 0;

    bus_type[nr] = b == &chipmem_bank || b == &chipmem_bank_ce2 ? (aga || model >= 30 ? BUS_CHIP32 : BUS_CHIP16)
		 : b == &custom_bank || b == &bogomem_bank ? BUS_CHIP16
		 : b == &cia_bank || b == &clock_bank ? BUS_CIA : BUS_FAST32;
#ifdef CD32
    if (cd32_enabled && b == &kickmem_bank)	/* its ROM has 16 bits */
	bus_type[nr] = BUS_FAST16;
#endif
}

static when seq;		/* the sequencer has got this far */
static when op_done;		/* and here the last instruction is complete */
static when bus_free;		/* end of the last bus cycle */
static when chip_time;		/* the last one we know, see ce_end () */

/*
 * One operand, as many bus cycles as it takes. The first one starts at the given time
 * if the bus is free. Returns when it is complete. The data is transferred in between.
 */
static when bus (uaecptr addr, int size, int write, uae_u32 *data, when start)
{
    int type = bus_type[bankindex (addr)], cycles;

    if (LATER (bus_free, start))
	start = bus_free;

    if (type <= BUS_FAST16) {
	cycles = type == BUS_FAST32 ? ((addr & 3) + size > 4 ? 2 : 1) : (addr & 1) + size > 2 ? 2 : 1;
	bus_free = start + (long) cycles * bus_clocks * clk;
	if (write) {
	    if (size == 4)
		phys_bank (addr).lput (addr, *data);
	    else if (size == 2)
		phys_bank (addr).wput (addr, *data);
	    else
		phys_bank (addr).bput (addr, *data);
	} else
	    *data = size == 4 ? phys_bank (addr).lget (addr) : size == 2 ? phys_bank (addr).wget (addr)
		  : phys_bank (addr).bget (addr);
	return bus_free;
    }

    ce_advance (start);
    if (type == BUS_CIA) {			/* cia.c waits by itself */
	if (write) {
	    if (size == 4)
		phys_bank (addr).lput (addr, *data);
	    else if (size == 2)
		phys_bank (addr).wput (addr, *data);
	    else
		phys_bank (addr).bput (addr, *data);
	} else
	    *data = size == 4 ? phys_bank (addr).lget (addr) : size == 2 ? phys_bank (addr).wget (addr)
		  : phys_bank (addr).bget (addr);
	return bus_free = chip_time = get_cycles ();
    }

    if (size == 4 && (type == BUS_CHIP16 || (addr & 3))) {
	if (addr & 1) {
	    /* three cycles, but nobody will notice the order */
	    ce_chip_slot ();
	    ce_chip_slot_end (write);
	}
	ce_chip_slot ();
	if (write)
	    phys_bank (addr).wput (addr, *data >> 16);
	else
	    *data = phys_bank (addr).wget (addr) << 16;
	ce_chip_slot_end (write);
	addr += 2;
	ce_chip_slot ();
	if (write)
	    phys_bank (addr).wput (addr, *data & 0xffff);
	else
	    *data |= phys_bank (addr).wget (addr) & 0xffff;
    } else {
	if (size == 2 && (addr & 3) == 3) {
	    ce_chip_slot ();
	    ce_chip_slot_end (write);
	}
	ce_chip_slot ();
	if (write) {
	    if (size == 4)
		phys_bank (addr).lput (addr, *data);
	    else if (size == 2)
		phys_bank (addr).wput (addr, *data);
	    else
		phys_bank (addr).bput (addr, *data);
	} else
	    *data = size == 4 ? phys_bank (addr).lget (addr) : size == 2 ? phys_bank (addr).wget (addr)
		  : phys_bank (addr).bget (addr);
    }
    ce_chip_slot_end (write);
    return bus_free = chip_time = get_cycles ();
}

/* The rest of a line of the 68040 and 68060, after the word which is needed */
static void fill_line (uaecptr addr)
{
    int i;

    if (bus_type[bankindex (addr)] <= BUS_FAST16)
	bus_free += 3 * 2 * clk;
    else {
	for (i = 0; i < 3; i++) {
	    ce_chip_slot ();
	    ce_chip_slot_end (0);
	}
	bus_free = chip_time = get_cycles ();
    }
}

/***************************************************************************
 * Caches
 */

static uae_u32 cacr;

/* 68020: 64 long words. 68030: the same in 16 lines, of instructions and of data. */
static struct { uae_u32 tag, data; } icache[64];
static uae_u32 dcache[64];
#define VALID 1
#define SUPER 2

/* 68040 and 68060: 4 ways, lines of 16 bytes */
#define MAXSETS 128
struct big_cache { uae_u32 tag[MAXSETS][4]; uae_u8 next[MAXSETS]; };
static struct big_cache big_i, big_d;
static int big_sets;

static int big_hit (struct big_cache *c, uaecptr addr, int allocate)
{
    unsigned int set = (addr >> 4) & (big_sets - 1);
    uae_u32 *t = c->tag[set], tag = (addr & ~15) | VALID;

    if (t[0] == tag || t[1] == tag || t[2] == tag || t[3] == tag)
	return 1;
    if (allocate)
	t[c->next[set]++ & 3] = tag;
    return 0;
}

void ce_flush (int caches)
{
    if (caches & 1) {
	memset (dcache, 0, sizeof dcache);
	memset (&big_d, 0, sizeof big_d);
    }
    if (caches & 2) {
	memset (icache, 0, sizeof icache);
	memset (&big_i, 0, sizeof big_i);
    }
}

void ce_cacr (uae_u32 v)
{
    cacr = v;
    if (model < 40)
	ce_flush ((v & 0x800 ? 1 : 0) | (v & 8 ? 2 : 0));	/* clearing one entry clears all */
    if (model < 40 && (v & 4))
	ce_flush (2);
    if (model == 30 && (v & 0x400))
	ce_flush (1);
}

/* Chip RAM, registers and the CIAs are not cached: the DMA would not be seen */
#define CACHEABLE(addr) (bus_type[bankindex (addr)] <= BUS_FAST16)

/***************************************************************************
 * Instructions
 */

#define AHEAD 8			/* long words, a power of 2 */
static struct { uaecptr addr; uae_u32 data; when ready; } stream[AHEAD];
static uaecptr stream_next;	/* next long word to fetch */
static uaecptr stream_pc;	/* where the program should go on */

static void fetch (uaecptr addr, when start)
{
    unsigned int n = (addr >> 2) & (AHEAD - 1);
    uae_u32 data;
    when ready = start;

    if (model < 40) {
	unsigned int line = (addr >> 2) & 63;
	uae_u32 tag = (addr & ~255) | VALID | (regs.s ? SUPER : 0);

	if ((cacr & 1) && icache[line].tag == tag)
	    data = icache[line].data;
	else {
	    ready = bus (addr, 4, 0, &data, start);
	    if ((cacr & 3) == 1) {
		icache[line].tag  = tag;
		icache[line].data = data;
	    }
	}
    } else {
	int on = (cacr & 0x8000) != 0;

	if (on && big_hit (&big_i, addr, 1))
	    data = phys_bank (addr).lget (addr);
	else {
	    ready = bus (addr, 4, 0, &data, start);
	    if (on)
		fill_line (addr);
	}
    }
    stream[n].addr  = addr;
    stream[n].data  = data;
    stream[n].ready = ready;
}

/* State of the current instruction */
static const struct timing *cur;
static int     phase;		/* 0 = address, 1 = operation */
static int     accesses;	/* of the operation */
static when    ea_start, op_start, op_end, access_start, access_end, release;
static int     last_write, length, extra;
static uae_u16 ext1;
static int     period;
static int     indirect;	/* the address itself comes from memory */

static uae_u8 piece[AHEAD * 4] __attribute__ ((aligned (4)));

/* 68060 */
static int     pair_free;	/* the first pipeline has just started one */
static int     pair_reg;	/* and this register changes, or -1 */
static struct { uaecptr pc; int taken; } branches[256];

void ce_restart (void)
{
    int i;

    seq = op_done = bus_free = get_cycles ();
    stream_pc = 1;
    pair_free = 0;
    for (i = 0; i < AHEAD; i++)
	stream[i].addr = 1;
}

static void operation (when address_done)
{
    int h = cur->oh, t = cur->et;

    phase    = 1;
    op_start = address_done - (long) (h < t ? h : t) * clk;
    op_end   = op_start + (long) (cur->oc + extra) * clk;
    release  = op_end - (long) cur->ot * clk;
}

/* The words behind the opcode change the time */
static void dynamic (void)
{
    int n, m;

    switch (cur->dyn) {
	case DYN_MOVEML:
	case DYN_MOVELM:
	    for (m = ext1, n = 0; m; m &= m - 1)
		n++;
	    if (model < 40)
		extra = cur->dyn == DYN_MOVEML ? 4 * n : bus_clocks * n;
	    else
		extra = n;
	    break;
	case DYN_BF:
	    if (model < 40 && !(ext1 & 0x800) && ((ext1 >> 6) & 7) + (((ext1 - 1) & 31) + 1) > 32)
		extra = 6;			/* five bytes */
	    break;
	case DYN_DIVMUL:
	    if (model < 40 && cur->oc >= 78 && (ext1 & 0x800))
		extra = 12;			/* signed */
	    break;
	case DYN_FPU: {
	    /* 68882; an operation takes as long as the FPU, there is no overlap */
	    static const uae_u8 t[2][6] = { { 40, 56, 76, 108, 110, 200 }, { 1, 3, 5, 38, 103, 200 } };
	    int f = ext1 & 0x7f, k = 0;

	    if ((regs.pc_p[1] & 0xc0) || (ext1 & 0x8000)) {
		extra = model < 40 ? 8 : 2;
		break;
	    }
	    if (f == 0x22 || f == 0x28 || f == 0x38 || (f & 0x7b) == 0x62 || (f & 0x7b) == 0x68) k = 1;
	    else if (f == 0x23 || f == 0x24 || f == 0x27 || f == 0x63 || f == 0x67) k = 2;
	    else if (f == 0x20 || f == 0x60 || f == 0x64) k = 3;
	    else if (f == 4 || f == 0x41 || f == 0x45) k = 4;
	    else if (f != 0 && f != 0x18 && f != 0x1a && f != 0x40 && f != 0x44) k = 5;
	    extra = t[model >= 40][k];
	    break;
	}
    }
}

/*
 * Before an instruction: fetches it and the words behind it, tells the time when it
 * starts, and lets the opcode read what the prefetch has read - not what is in memory
 * now.
 */
void ce_begin (uaecptr pc)
{
    when start, ready;
    uaecptr a, end;
    uae_u16 opcode;
    int i, head, tail;

    /* STOP, or something else let time pass */
    if (LATER (get_cycles (), bus_free) && LATER (get_cycles (), seq))
	seq = op_done = bus_free = get_cycles ();

    if (pc != stream_pc) {
	/* A branch: nothing of what was fetched is of use */
	stream_next = pc & ~3;
	for (i = 0; i < AHEAD; i++)
	    stream[i].addr = 1;
    }

    /* The opcode itself */
    a = pc & ~3;
    while (LATER ((when) a + 4, (when) stream_next)) {
	fetch (stream_next, seq);
	stream_next += 4;
    }
    i      = (a >> 2) & (AHEAD - 1);
    opcode = pc & 2 ? stream[i].data & 0xffff : stream[i].data >> 16;
    cur    = &timings[timing_of[opcode]];
    length = cur->len;
    extra  = 0;
    indirect = 0;

    /* All of it, and three words ahead unless it is a branch */
    end = pc + length + (cur->flags & T_BRANCH ? 0 : 4);
    if (cur->brief || cur->dyn) {
	uaecptr b = pc + (cur->brief ? cur->brief : 2);

	if (LATER ((when) b + 2, (when) end))
	    end = b + 2;
    }
    while (LATER ((when) end, (when) stream_next)) {
	fetch (stream_next, LATER (stream_next, pc + length - 1) ? op_done : seq);
	stream_next += 4;
    }

#define WORD(p) ((p) & 2 ? stream[((p) >> 2) & (AHEAD - 1)].data & 0xffff : stream[((p) >> 2) & (AHEAD - 1)].data >> 16)
    if (cur->brief) {
	uae_u16 w = WORD (pc + cur->brief);

	if (w & 0x100) {	/* the long form */
	    int bd = (w >> 4) & 3, od = w & 3;

	    length += (bd == 2 ? 2 : bd == 3 ? 4 : 0) + (od == 2 ? 2 : od == 3 ? 4 : 0);
	    if (w & 7)
		indirect = 1;
	    if (model < 40)
		extra = (bd == 3 ? 6 : 2) + (w & 7 ? 4 : 0) + (od >= 2 ? 2 : 0);
	    else
		extra = 2;
	    end = pc + length + 2;
	    while (LATER ((when) end, (when) stream_next)) {
		fetch (stream_next, seq);
		stream_next += 4;
	    }
	}
    }
    ext1 = 0;
    if (cur->dyn && cur->len > 2) {
	ext1 = WORD (pc + 2);
	dynamic ();
    }

    /* It cannot start before its last word is there */
    ready = seq;
    for (a = pc & ~3; LATER ((when) pc + length, (when) a); a += 4) {
	i = (a >> 2) & (AHEAD - 1);
	if (stream[i].addr == a && LATER (stream[i].ready, ready))
	    ready = stream[i].ready;
    }

    /* Overlap with the last one */
    if (LATER (seq, op_done))
	op_done = seq;
    head  = cur->eh + (cur->et == 0 && cur->eh == cur->ec ? cur->oh : 0);
    tail  = (long) (op_done - seq);
    start = op_done - (tail < head * clk ? tail : head * clk);
    if (LATER (ready, start))
	start = ready;

    /* The words in one piece */
    a = pc & ~3;
    for (i = 0; i < AHEAD; i++, a += 4) {
	unsigned int n = (a >> 2) & (AHEAD - 1);

	if (stream[n].addr == a)
	    *(uae_u32 *) (piece + 4 * i) = stream[n].data;
	else if (i < 6)
	    *(uae_u32 *) (piece + 4 * i) = phys_bank (a).lget (a);
    }
    regs.pc   = pc;
    regs.pc_p = regs.pc_oldp = piece + (pc & 2);

    accesses   = 0;
    last_write = 0;
    access_end = start;
    period     = cur->period;
    ea_start   = start;
    phase      = 0;
    if (!(cur->flags & T_EAREAD))
	operation (start + (long) cur->ec * clk);
    chip_time = get_cycles ();
    ce_busy = 1;
}

/* An operand. Returns with it done; chip RAM is accessed at the right time. */
static void operand (uaecptr addr, int size, int write, uae_u32 *data)
{
    when start, end;

    if (indirect) {		/* first the pointer */
	indirect = 0;
	start = ea_start + 4 * clk;
	end   = bus (addr, size, write, data, start);
	if (LATER (end, start + 2 * clk)) {
	    long wait = end - start - 2 * clk;

	    ea_start += wait;
	    op_start += wait;
	    op_end   += wait;
	    release  += wait;
	}
	return;
    }
    if (phase == 0 && !write)
	start = ea_start + (long) (cur->ec > 2 ? cur->ec - 2 : 0) * clk;
    else {
	if (phase == 0)
	    operation (ea_start + (long) cur->ec * clk);
	if (accesses == 0)
	    start = op_start + (long) cur->pre * clk;
	else {
	    start = access_start + (long) period * clk;
	    if (LATER (access_end, start))
		start = access_end;
	}
    }

    if (model >= 30 && CACHEABLE (addr)) {
	int hit;

	if (model == 30) {
	    unsigned int line = (addr >> 2) & 63;
	    uae_u32 tag = (addr & ~255) | VALID | (regs.s ? SUPER : 0);

	    hit = (cacr & 0x100) && dcache[line] == tag && (addr & 3) + size <= 4;
	    if (!hit && (cacr & 0x300) == 0x100 && (!write || (cacr & 0x2000) || size == 4))
		dcache[line] = tag;
	    if (write)
		hit = 0;		/* always goes through */
	} else
	    hit = (cacr & 0x80000000) && big_hit (&big_d, addr, 1);
	if (hit) {
	    if (write) {
		if (size == 4) phys_bank (addr).lput (addr, *data);
		else if (size == 2) phys_bank (addr).wput (addr, *data);
		else phys_bank (addr).bput (addr, *data);
	    } else
		*data = size == 4 ? phys_bank (addr).lget (addr) : size == 2 ? phys_bank (addr).wget (addr)
		      : phys_bank (addr).bget (addr);
	    end = start + (model >= 40 ? 0 : 2 * clk);
	    goto done;
	}
    }
    end = bus (addr, size, write, data, start);
    if (model >= 40 && (cacr & 0x80000000) && CACHEABLE (addr))
	fill_line (addr);

done:
    if (phase == 0) {
	operation (end);
	return;
    }
    accesses++;
    access_start = start;
    access_end   = end;
    last_write   = write;
}

/* After the instruction: when is the sequencer free, when is all of it done? */
void ce_end (uaecptr pc)
{
    uaecptr next = m68k_getpc (&regs);
    int taken = cur->flags & T_BRANCH ? next != pc + length : next <= pc || next > pc + 24;

#ifndef JIT
    /* Take back the cycles which the opcode has counted (cpu_fast.h) */
    if (ce_busy)
	cycle_state->budget += get_cycles () - chip_time;
#endif
    ce_busy = 0;
    if (phase == 0)
	operation (ea_start + (long) cur->ec * clk);

    if (model < 40) {
	if (cur->dyn == DYN_BCC) {
	    if (!taken) {
		op_end  = op_start + (length == 2 ? 4 : 6) * clk;
		release = op_end;
	    }
	} else if (cur->dyn == DYN_DBCC && !taken && (m68k_dreg (&regs, piece[(pc & 2) + 1] & 7) & 0xffff) == 0xffff) {
	    op_end  = op_start + 10 * clk;
	    release = op_end;
	}
    } else if (cur->dyn == DYN_BCC || cur->dyn == DYN_DBCC) {
	if (model == 60) {
	    unsigned int n = (pc >> 1) & 255;
	    int guess = branches[n].pc == pc ? branches[n].taken : LATER ((when) pc, (when) next);

	    if (guess != taken)
		op_end += 7 * clk;
	    branches[n].pc    = pc;
	    branches[n].taken = taken;
	} else if (!taken)
	    op_end += clk;
	release = op_end;
    }

    if (accesses) {
	if (last_write && cur->post == 0) {
	    /* the bus controller completes it alone */
	    when free = access_start + (long) ((model == 20 ? 3 : 2) - (cur->ot < 2 ? cur->ot : 2)) * clk;

	    if (model >= 40)
		free = op_end;
	    if (LATER (release, free))
		free = release;
	    release = free;
	    if (LATER (access_end, op_end))
		op_end = access_end;
	    if (LATER (release, op_end))
		release = op_end;
	} else {
	    when e = access_end + (long) cur->post * clk;

	    if (LATER (e, op_end))
		op_end = e;
	    release = op_end;
	}
    }

    if (model >= 40 && (piece[pc & 2] & 0xff) == 0xf4)		/* CINV, CPUSH */
	ce_flush ((piece[(pc & 2) + 1] >> 6) & 3);

    if (model == 60) {
	/* The second pipeline takes a simple instruction which does not need what the
	 * first one has just made */
	const struct instr *in = &table68k[do_get_mem_word ((uae_u16 *) (piece + (pc & 2)))];
	int dreg = in->duse && in->dmode <= Areg ? in->dreg + (in->dmode == Areg ? 8 : 0) : -1;
	int only =  !in->duse && in->suse && in->smode == Dreg ? in->sreg : -1;
	int sreg = in->suse && in->smode <= Apdi ? in->sreg + (in->smode != Dreg ? 8 : 0) : -1;
	int breg = in->duse && in->dmode > Areg && in->dmode <= Ad8r ? in->dreg + 8 : -1;
	int simple = (cur->flags & T_SIMPLE) && cur->oc == 1;

	if (pair_free && simple && !((cur->flags & T_MEMORY) && pair_free == 2)
	    && (pair_reg < 0 || (pair_reg != dreg && pair_reg != sreg && pair_reg != breg))) {
	    op_end  -= clk;
	    release  = op_end;
	    pair_free = 0;
	} else {
	    pair_free = simple ? (cur->flags & T_MEMORY ? 2 : 1) : 0;
	    pair_reg  = dreg >= 0 ? dreg : only;
	}
    }

    if (LATER (op_done, op_end))
	op_end = op_done;		/* never before the last one */
    seq     = release;
    op_done = op_end;

    stream_pc = next;
    if (taken)
	stream_pc = 1;
    if (LATER (seq, get_cycles ()))
	ce_advance (seq);
}

/* The frame of an interrupt */
void ce_exception_begin (void)
{
    static const struct timing interrupt = { 0,0,0, 0,0,26, 8,2,8, 2, 0, T_BRANCH, 0 };

    if (LATER (get_cycles (), seq))
	seq = get_cycles ();
    if (LATER (seq, op_done))
	op_done = seq;
    cur        = &interrupt;
    extra      = 0;
    indirect   = 0;
    accesses   = 0;
    last_write = 0;
    period     = cur->period;
    length     = 0;
    ea_start   = op_done;
    operation (op_done);
    ce_busy = 1;
}

void ce_exception_end (void)
{
    when e = access_end + (long) cur->post * clk;

    ce_busy = 0;
    if (accesses && LATER (e, op_end))
	op_end = e;
    seq = op_done = op_end;
    stream_pc = 1;
    ce_advance (seq);
}

/***************************************************************************
 * The bank
 */

static uae_u32 REGPARAM2 ce_lget (uaecptr addr)
{
    uae_u32 v;

    if (!ce_busy)
	return phys_bank (addr).lget (addr);
    operand (addr, 4, 0, &v);
    return v;
}

static uae_u32 REGPARAM2 ce_wget (uaecptr addr)
{
    uae_u32 v;

    if (!ce_busy)
	return phys_bank (addr).wget (addr);
    operand (addr, 2, 0, &v);
    return v;
}

static uae_u32 REGPARAM2 ce_bget (uaecptr addr)
{
    uae_u32 v;

    if (!ce_busy)
	return phys_bank (addr).bget (addr);
    operand (addr, 1, 0, &v);
    return v;
}

static void REGPARAM2 ce_lput (uaecptr addr, uae_u32 v)
{
    if (!ce_busy)
	phys_bank (addr).lput (addr, v);
    else
	operand (addr, 4, 1, &v);
}

static void REGPARAM2 ce_wput (uaecptr addr, uae_u32 v)
{
    if (!ce_busy)
	phys_bank (addr).wput (addr, v);
    else
	operand (addr, 2, 1, &v);
}

static void REGPARAM2 ce_bput (uaecptr addr, uae_u32 v)
{
    if (!ce_busy)
	phys_bank (addr).bput (addr, v);
    else
	operand (addr, 1, 1, &v);
}

static int REGPARAM2 ce_check (uaecptr addr, uae_u32 size)
{
    return phys_bank (addr).check (addr, size);
}

static uae_u8 *REGPARAM2 ce_xlate (uaecptr addr)
{
    return phys_bank (addr).xlateaddr (addr);
}

static addrbank ce_bank = {
    ce_lget, ce_wget, ce_bget,
    ce_lput, ce_wput, ce_bput,
    ce_xlate, ce_check, NULL
};

void ce_update (void)
{
    static int built_for;
    int on = currprefs.cpu_cycle_exact && currprefs.cpu_level >= 2 && !mmu_on;
    unsigned int i;

    ce_busy = 0;
    model = currprefs.cpu_level == 6 ? 60 : currprefs.cpu_level == 4 ? 40 : currprefs.cpu_030 ? 30 : 20;
    clk   = model == 20 ? 128 : model == 60 ? 36 : 73;	/* 14.2, 50 and 25 MHz */
    bus_clocks = model == 20 ? 3 : model == 30 ? 3 : model == 40 ? 4 : 6;
    big_sets   = model == 60 ? 128 : 64;
    if (on && built_for != model) {
	build_timings ();
	built_for = model;
    }
    if (on != ce_on) {
	ce_on = on;
	if (!mmu_on)
	    shadow_banks (on ? &ce_bank : 0);
	update_68k_cycles ();
	is_lastline = 0;
	reset_frame_rate_hack ();
	set_special (&regs, SPCFLAG_MODE_CHANGE);
    }
    if (on)
	for (i = 0; i < MEMORY_BANKS; i++)
	    ce_new_bank (i);
    ce_flush (3);
    ce_restart ();
}
