/*
 * E-UAE - The portable Amiga emulator
 *
 * MMU of the 68030, 68040 and 68060
 *
 * While the MMU is on, all memory banks are replaced by one which translates the
 * address and then calls the real one. So this costs nothing when it is off.
 * An access which fails leaves the instruction by a long jump; m68k_run_mmu() in
 * newcpu.c then restores the registers and calls the exception handler.
 *
 * Not emulated: the function codes of MOVES (they are always those of a normal
 * access), cache modes, and the limits in tables of the 68030.
 */

#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "memory.h"
#include "custom.h"
#include "newcpu.h"
#include "savestate.h"
#include "mmu.h"
#include "cpu_timing.h"

struct mmu_regs  mmu;
struct mmu_fault mmu_fault;
int   banks_shadowed;
int   mmu_on, mmu_busy, mmu_model;
void *mmu_jump[5];

addrbank *mmu_phys_banks[MEMORY_BANKS];

#define phys_bank(a) (*mmu_phys_banks[bankindex (a)])

/* Translations which were used lately, for units of up to 4 KB */
#define ATC_SIZE 256
static struct { uae_u32 tag; uae_u32 phys; } atc[4][ATC_SIZE];
static int     atc_shift = 12;
static uae_u32 atc_mask  = 0xfff;	/* the part which is not translated */

static struct { int armed; uaecptr pc, addr; int write; uae_u32 data; } skip;

/* Reasons for a 68060 */
#define FSLW_PTA 0x1000
#define FSLW_PTB 0x0800
#define FSLW_PF  0x0200
#define FSLW_SP  0x0100
#define FSLW_WP  0x0080

/* The page of the last instruction */
static struct { uaecptr page; int super, valid; uae_u8 *p; int joined; } code;

void mmu_flush (void)
{
    code.valid = 0;
    memset (atc, 0, sizeof atc);
}

/***************************************************************************
 * Tables
 */

STATIC_INLINE uae_u32 table_get (uaecptr a)
{
    return phys_bank (a).lget (a);
}

STATIC_INLINE void table_set (uaecptr a, uae_u32 old, uae_u32 bits, int change)
{
    if (change && (old & bits) != bits)
	phys_bank (a).lput (a, old | bits);
}

/* Transparent translation registers of the 68040 */
static int ttr40 (uae_u32 tt, uaecptr addr, int super)
{
    if (!(tt & 0x8000))
	return 0;
    if (!(tt & 0x4000) && ((tt >> 13) & 1) != (uae_u32) super)
	return 0;
    return !(((addr ^ tt) & ~((tt << 8) & 0xff000000)) & 0xff000000);
}

/* Tells if the access is allowed. flags are those of the MMUSR of a 68040. */
static int translate40 (uaecptr addr, int super, int write, int code, int change, uaecptr *phys, uae_u32 *flags)
{
    uae_u32 tt0 = code ? mmu.itt0 : mmu.dtt0, tt1 = code ? mmu.itt1 : mmu.dtt1;
    uae_u32 d, wp = 0;
    uaecptr a;
    int big = (mmu.tc & 0x4000) != 0, i;
    uae_u32 pmask = big ? 0x1fff : 0xfff;

    *flags = 0;
    for (i = 0; i < 2; i++) {
	uae_u32 tt = i ? tt1 : tt0;

	if (ttr40 (tt, addr, super)) {
	    *phys  = addr;
	    *flags = 3;			/* T, R */
	    if (write && (tt & 4)) {
		mmu_fault.fslw = FSLW_WP;
		return 0;
	    }
	    return 1;
	}
    }

    a = ((super ? mmu.srp : mmu.urp) & ~0x1ff) + ((addr >> 25) << 2);
    d = table_get (a);
    if (!(d & 2)) {
	mmu_fault.fslw = FSLW_PTA;
	return 0;
    }
    table_set (a, d, 8, change);
    wp |= d;

    a = (d & ~0x1ff) + (((addr >> 18) & 127) << 2);
    d = table_get (a);
    if (!(d & 2)) {
	mmu_fault.fslw = FSLW_PTB;
	return 0;
    }
    table_set (a, d, 8, change);
    wp |= d;

    a = big ? (d & ~0x7f) + (((addr >> 13) & 31) << 2) : (d & ~0xff) + (((addr >> 12) & 63) << 2);
    d = table_get (a);
    if ((d & 3) == 2) {			/* indirect */
	a = d & ~3;
	d = table_get (a);
	if ((d & 3) == 2)
	    d = 0;
    }
    if (!(d & 3)) {
	mmu_fault.fslw = FSLW_PF;
	return 0;
    }
    wp     = (wp | d) & 4;
    *phys  = (d & ~pmask) | (addr & pmask);
    *flags = (d & 0x7f0) | wp | 1;
    if ((d & 0x80) && !super) {
	mmu_fault.fslw = FSLW_SP;
	return 0;
    }
    if (write && wp) {
	mmu_fault.fslw = FSLW_WP;
	return 0;
    }
    table_set (a, d, write ? 0x18 : 8, change);
    if (change && write)
	*flags |= 0x10;
    return 1;
}

/* The same for the 68030, with the flags of its MMUSR */
static int translate30 (uaecptr addr, int super, int write, int code, int change, uaecptr *phys, uae_u32 *flags)
{
    uae_u32 tc = mmu.tc30, *root = super && (tc & 0x02000000) ? mmu.srp30 : mmu.crp30;
    int fc = (super ? 4 : 0) | (code ? 2 : 1), i, level = 0;
    int ps = (tc >> 20) & 15, is = (tc >> 16) & 15;
    int widths[5], n = 0, left = 32 - is, dt;
    uae_u32 lo, wp = 0, s = 0, d = 0;
    uaecptr a = 0;

    *flags = 0;
    for (i = 0; i < 2; i++) {
	uae_u32 tt = mmu.tt30[i], ignore = tt & 7;

	if ((tt & 0x8000) && !(((addr ^ tt) & ~((tt << 8) & 0xff000000)) & 0xff000000)
	    && !((fc ^ (tt >> 4)) & 7 & ~ignore)
	    && ((tt & 0x100) || ((tt >> 9) & 1) == (uae_u32) !write)) {
	    *phys  = addr;
	    *flags = 0x40;
	    return 1;
	}
    }

    if (tc & 0x01000000)
	widths[n++] = -1;		/* a table for the function codes */
    for (i = 12; i >= 0 && ((tc >> i) & 15); i -= 4)
	widths[n++] = (tc >> i) & 15;

    dt = root[0] & 3;
    lo = root[1];
    for (i = 0; ; i++) {
	uae_u32 hi, index;
	int     size = dt == 3 ? 8 : 4;

	if (dt == 0) {			/* invalid */
	    *flags |= 0x400 | level;
	    return 0;
	}
	if (dt == 1)			/* a page, maybe a large one */
	    break;
	if (i < n) {
	    if (widths[i] < 0)
		index = fc;
	    else {
		left -= widths[i];
		index = left < 0 ? 0 : (addr >> left) & ((1 << widths[i]) - 1);
	    }
	    a = (lo & ~15) + index * size;
	} else if (i == n)
	    a = lo & ~3;		/* indirect */
	else {
	    *flags |= 0x400 | level;
	    return 0;
	}
	hi = table_get (a);
	level++;
	dt = hi & 3;
	if (i == n && dt != 1)
	    dt = 0;
	wp |= hi & 4;
	if (size == 8) {
	    s |= hi & 0x100;
	    lo = table_get (a + 4);
	} else
	    lo = hi;
	d = hi;
	if (dt >= 2)
	    table_set (a, hi, 8, change);
	else if (dt == 1)
	    table_set (a, hi, write && !wp ? 0x18 : 8, change && !(s && !super));
    }
    if (left < ps || left > 31)
	left = left > 31 ? 32 : ps;
    {
	uae_u32 pmask = left >= 32 ? 0xffffffff : (1 << left) - 1;
	*phys = ((lo & ~0xff) & ~((1 << ps) - 1)) + (addr & pmask);
    }
    *flags |= level | (wp ? 0x800 : 0) | (d & 0x10 ? 0x200 : 0) | (s ? 0x2000 : 0);
    if (s && !super)
	return 0;
    if (write && wp)
	return 0;
    return 1;
}

int mmu_translate (uaecptr addr, int super, int write, int code, int change, uaecptr *phys, uae_u32 *flags)
{
    return mmu_model == 30 ? translate30 (addr, super, write, code, change, phys, flags)
			   : translate40 (addr, super, write, code, change, phys, flags);
}

/***************************************************************************
 * Access of the CPU
 */

static int     failed;		/* the access is to be left out */
static uaecptr current_pc;	/* of the instruction */

static uaecptr access_failed (uaecptr addr, int write, int code, int size, uae_u32 data)
{
    failed = 0;
    if (!mmu_busy)
	return addr;		/* the emulator itself: rather this than nothing */

    if (skip.armed && !code && skip.addr == addr && skip.write == write && skip.pc == current_pc) {
	failed = 1;
	return addr;
    }
    mmu_fault.pc    = current_pc;
    mmu_fault.addr  = addr;
    mmu_fault.data  = data;
    mmu_fault.write = write;
    mmu_fault.size  = size;
    mmu_fault.code  = code;
    mmu_fault.super = regs.s != 0;
    __builtin_longjmp (mmu_jump, 1);
}

static uaecptr slow_physical (uaecptr addr, int write, int code, int size, uae_u32 data)
{
    int     super = regs.s != 0, set = (super ? 2 : 0) | write;
    uae_u32 flags, n = (addr >> atc_shift) & (ATC_SIZE - 1);
    uaecptr phys;

    if (!mmu_translate (addr, super, write, code, 1, &phys, &flags))
	return access_failed (addr, write, code, size, data);
    if (!code) {
	/* An address with bit 0 set marks a valid entry */
	atc[set][n].tag  = (addr & ~atc_mask) | 1;
	atc[set][n].phys = phys & ~atc_mask;
    }
    return phys;
}

STATIC_INLINE uaecptr physical (uaecptr addr, int write, int size, uae_u32 data)
{
    int     set = (regs.s ? 2 : 0) | write;
    uae_u32 n = (addr >> atc_shift) & (ATC_SIZE - 1);

    if (atc[set][n].tag == ((addr & ~atc_mask) | 1))
	return atc[set][n].phys | (addr & atc_mask);
    return slow_physical (addr, write, 0, size, data);
}

static uae_u32 REGPARAM2 mmu_bget (uaecptr addr)
{
    uaecptr p = physical (addr, 0, 1, 0);

    if (failed) {
	failed = 0;
	return skip.data & 0xff;
    }
    return phys_bank (p).bget (p);
}

static uae_u32 REGPARAM2 mmu_wget (uaecptr addr)
{
    uaecptr p;

    if ((addr & atc_mask) == atc_mask)
	return (mmu_bget (addr) << 8) | mmu_bget (addr + 1);
    p = physical (addr, 0, 2, 0);
    if (failed) {
	failed = 0;
	return skip.data & 0xffff;
    }
    return phys_bank (p).wget (p);
}

static uae_u32 REGPARAM2 mmu_lget (uaecptr addr)
{
    uaecptr p;

    if ((addr & atc_mask) > atc_mask - 3) {
	if (addr & 1)
	    return (mmu_bget (addr) << 24) | (mmu_wget (addr + 1) << 8) | mmu_bget (addr + 3);
	return (mmu_wget (addr) << 16) | mmu_wget (addr + 2);
    }
    p = physical (addr, 0, 4, 0);
    if (failed) {
	failed = 0;
	return skip.data;
    }
    return phys_bank (p).lget (p);
}

static void REGPARAM2 mmu_bput (uaecptr addr, uae_u32 v)
{
    uaecptr p = physical (addr, 1, 1, v);

    if (failed)
	failed = 0;
    else
	phys_bank (p).bput (p, v);
}

static void REGPARAM2 mmu_wput (uaecptr addr, uae_u32 v)
{
    uaecptr p;

    if ((addr & atc_mask) == atc_mask) {
	mmu_bput (addr, (v >> 8) & 255);
	mmu_bput (addr + 1, v & 255);
	return;
    }
    p = physical (addr, 1, 2, v);
    if (failed)
	failed = 0;
    else
	phys_bank (p).wput (p, v);
}

static void REGPARAM2 mmu_lput (uaecptr addr, uae_u32 v)
{
    uaecptr p;

    if ((addr & atc_mask) > atc_mask - 3) {
	if (addr & 1) {
	    mmu_bput (addr, v >> 24);
	    mmu_wput (addr + 1, (v >> 8) & 0xffff);
	    mmu_bput (addr + 3, v & 255);
	} else {
	    mmu_wput (addr, v >> 16);
	    mmu_wput (addr + 2, v & 0xffff);
	}
	return;
    }
    p = physical (addr, 1, 4, v);
    if (failed)
	failed = 0;
    else
	phys_bank (p).lput (p, v);
}

/* These two are for the emulator, which copies whole blocks, and never fail
 * with an exception. */
static int quiet_physical (uaecptr addr, uaecptr *phys)
{
    struct mmu_fault keep = mmu_fault;
    uae_u32 flags;
    int ok = mmu_translate (addr, regs.s != 0, 0, 0, 0, phys, &flags);

    mmu_fault = keep;
    return ok;
}

static int REGPARAM2 mmu_check (uaecptr addr, uae_u32 size)
{
    uaecptr first, next;
    uae_u32 n;

    if (!quiet_physical (addr, &first))
	return 0;
    for (n = atc_mask + 1 - (addr & atc_mask); n < size; n += atc_mask + 1)
	if (!quiet_physical (addr + n, &next) || next != first + n)
	    return 0;
    return phys_bank (first).check (first, size);
}

static uae_u8 *REGPARAM2 mmu_xlate (uaecptr addr)
{
    static uae_u8 nowhere[256];
    uaecptr phys;

    return quiet_physical (addr, &phys) ? phys_bank (phys).xlateaddr (phys) : nowhere;
}

addrbank mmu_bank = {
    mmu_lget, mmu_wget, mmu_bget,
    mmu_lput, mmu_wput, mmu_bput,
    mmu_xlate, mmu_check, NULL
};

/***************************************************************************
 * Instructions
 */

#define LONGEST 22	/* bytes of an instruction */

/* The instruction at pc in one piece */
uae_u8 *mmu_code (uaecptr pc)
{
    uaecptr page = pc & ~atc_mask, off = pc & atc_mask, p;
    int super = regs.s != 0;

    current_pc = pc;
    if (!code.valid || code.page != page || code.super != super) {
	uae_u32 flags;
	uaecptr next;
	struct mmu_fault keep;

	code.valid = 0;
	p    = slow_physical (pc, 0, 1, 2, 0) & ~atc_mask;
	keep = mmu_fault;
	code.joined = mmu_translate (page + atc_mask + 1, super, 0, 1, 0, &next, &flags)
		      && next == p + atc_mask + 1 && ((next & 0xffff) || phys_bank (p).check (p, 0x20000));
	mmu_fault  = keep;
	code.p     = phys_bank (p).xlateaddr (p);
	code.page  = page;
	code.super = super;
	code.valid = 1;
    }
    if (off + LONGEST > atc_mask && !code.joined) {
	static uae_u8 piece[LONGEST + 2];
	static uaecptr touched;
	uae_u32 i;

	for (i = 0; i < LONGEST; i += 2) {
	    uaecptr a = pc + i;

	    if ((a & ~atc_mask) == page)
		*(uae_u16 *) (piece + i) = *(uae_u16 *) (code.p + (a & atc_mask));
	    else {
		uae_u32 flags;
		struct mmu_fault keep = mmu_fault;
		int ok = mmu_translate (a, super, 0, 1, 0, &p, &flags);

		mmu_fault = keep;
		if (!ok) {
		    /* Only an instruction which gets there may fail. As nobody
		     * knows that yet, the second attempt runs on into illegal
		     * instructions. */
		    if (touched != pc && i <= 2) {
			touched = pc;
			slow_physical (a, 0, 1, 2, 0);
		    }
		    *(uae_u16 *) (piece + i) = 0x4afc;
		} else
		    *(uae_u16 *) (piece + i) = phys_bank (p).wget (p);
	    }
	}
	return piece;
    }
    return code.p + off;
}

void mmu_skip_access (uae_u32 data)
{
    skip.armed = 1;
    skip.pc    = mmu_fault.pc;
    skip.addr  = mmu_fault.addr;
    skip.write = mmu_fault.write;
    skip.data  = data;
}

void mmu_opcode_done (uaecptr pc)
{
    if (skip.armed && skip.pc == pc)
	skip.armed = 0;
}

/***************************************************************************
 * On and off
 */

/* From map_banks () while the MMU is on */
void mmu_new_bank (unsigned int nr, addrbank *b)
{
    mmu_phys_banks[nr] = b;
    code.valid = 0;
    if (ce_on)
	ce_new_bank (nr);
}

void shadow_banks (addrbank *b)
{
    unsigned int i;

    if (b) {
	if (!banks_shadowed)
	    memcpy (mmu_phys_banks, mem_banks, sizeof mmu_phys_banks);
	banks_shadowed = 1;
	for (i = 0; i < MEMORY_BANKS; i++)
	    mem_banks[i] = b;
    } else if (banks_shadowed) {
	banks_shadowed = 0;
	memcpy (mem_banks, mmu_phys_banks, sizeof mmu_phys_banks);
    }
#ifndef JIT
    for (i = 0; i < MEMORY_BANKS; i++)
	if (mem_banks[i])
	    update_direct_access (i);
#endif
}

void mmu_update (void)
{
    int on = mmu_model == 30 ? (mmu.tc30 >> 31) != 0 : mmu_model ? (mmu.tc & 0x8000) != 0 : 0;

    /* The 68040.library of Commodore turns it on just for the cache modes, and
     * with it each access costs much more. So it has to be asked for. */
    if (on && !currprefs.cpu_mmu) {
	static int told;

	if (!told++)
	    write_log ("MMU: turned on by a program, but not in the settings (cpu_mmu)\n");
	on = 0;
    }
    atc_shift = 12;
    if (mmu_model == 30 && ((mmu.tc30 >> 20) & 15) < 12)
	atc_shift = (mmu.tc30 >> 20) & 15;
    if (atc_shift < 8)
	atc_shift = 8;
    atc_mask   = (1 << atc_shift) - 1;
    mmu_flush ();
    if (on == mmu_on)
	return;

    write_log ("MMU %s\n", on ? "on" : "off");
    mmu_on = on;
    shadow_banks (on ? &mmu_bank : 0);
    skip.armed = 0;
    ce_update ();
    set_special (&regs, SPCFLAG_MODE_CHANGE);	/* another loop */
}

#ifdef SAVESTATE

static struct mmu_regs restored;

uae_u8 *save_mmu (uae_u32 *len)
{
    uae_u8 *dst, *dstbak;
    const uae_u32 *r = (const uae_u32 *) &mmu;
    unsigned int i;

    if (!mmu_model)
	return 0;
    dstbak = dst = malloc (4 + sizeof mmu);
    save_u32 (mmu_model);
    for (i = 0; i < sizeof mmu / 4; i++)
	save_u32 (r[i]);
    *len = dst - dstbak;
    return dstbak;
}

const uae_u8 *restore_mmu (const uae_u8 *src, uae_u32 len)
{
    uae_u32 *r = (uae_u32 *) &restored;
    unsigned int i;

    restore_u32 ();
    for (i = 0; i < sizeof restored / 4 && 4 * i + 8 <= len; i++)
	r[i] = restore_u32 ();
    return src;
}

/* When CPU and memory are complete */
void restore_mmu_finish (void)
{
    mmu = restored;
    memset (&restored, 0, sizeof restored);
    mmu_update ();
}

#endif

void mmu_reset (void)
{
    currprefs.cpu_mmu = changed_prefs.cpu_mmu;
    mmu.tc   = 0;
    mmu.tc30 = 0;
    mmu.itt0 = mmu.itt1 = mmu.dtt0 = mmu.dtt1 = 0;
    mmu.tt30[0] = mmu.tt30[1] = 0;
    mmu_update ();
}
