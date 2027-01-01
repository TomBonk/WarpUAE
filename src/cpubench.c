 /*
  * E-UAE - The portable Amiga emulator
  *
  * uae -cpubench: speed of the 68k core alone, opcode by opcode. No events, no
  * chipset, everything in chip memory. The result goes to cpubench.txt.
  */
/* Included at the end of newcpu.c */

int cpubench_wanted;

#ifndef JIT

#ifdef __WARPOS__
# define BENCH_FILE "PROGDIR:cpubench.txt"
#else
# define BENCH_FILE "cpubench.txt"
#endif
#define BCODE 0x20000
#define BSUBR 0x1fff0	/* RTS */
#define BDATA 0x30000
#define BRUN  (4000000L * (CYCLE_UNIT / 2))	/* 68k cycles for each test */

struct test {
    const char *name;
    int copies;
    int n;
    uae_u16 op[34];
};

#define BSUB 0xfffe	/* 6100 and this: BSR.W to BSUBR */

static const struct test tests[] = {
    { "nop",                 64, 1, { 0x4e71 } },
    { "moveq #1,d0",         64, 1, { 0x7001 } },
    { "move.l d1,d0",        64, 1, { 0x2001 } },
    { "movea.l #x,a0",       64, 3, { 0x207c, 0x0003, 0x0000 } },
    { "clr.l d1",            64, 1, { 0x4281 } },
    { "neg.l d0",            64, 1, { 0x4480 } },
    { "ext.w d1",            64, 1, { 0x4881 } },
    { "ext.l d1",            64, 1, { 0x48c1 } },
    { "swap d1",             64, 1, { 0x4841 } },
    { "exg d0,d1",           64, 1, { 0xc141 } },
    { "add.l d0,d0",         64, 1, { 0xd080 } },
    { "add.w d0,d0",         64, 1, { 0xd040 } },
    { "addi.l #x,d0",        64, 3, { 0x0680, 0, 0x3039 } },
    { "addq.l #1,d0",        64, 1, { 0x5280 } },
    { "cmp.l d1,d0",         64, 1, { 0xb081 } },
    { "tst.l d0",            64, 1, { 0x4a80 } },
    { "lsl.l #2,d0",         64, 1, { 0xe588 } },
    { "mulu d1,d0",          64, 1, { 0xc0c1 } },
    { "move.l 4(a0),d0",     64, 2, { 0x2028, 4 } },
    { "move.w 4(a0),d0",     64, 2, { 0x3028, 4 } },
    { "move.l (a1),(a0)",    64, 1, { 0x2091 } },
    { "move.l d0,4(a0)",     64, 2, { 0x2140, 4 } },
    { "bra.s",               64, 1, { 0x6000 | 0 } },	/* see below */
    { "beq.s not taken",     64, 2, { 0x4a80, 0x6702 } },
    { "bne.s taken",         64, 2, { 0x4a80, 0x6602 } },
    { "bsr.w + rts",         64, 2, { 0x6100, BSUB } },
    { "movem.l (a6)+ 8 regs, lea", 32, 4, { 0x4cde, 0x00ff, 0x4dee, 0xffe0 } },
    { "nop, moveq",          64, 2, { 0x4e71, 0x7001 } },
    { "4 different",         32, 4, { 0x4e71, 0x7001, 0x2401, 0x4283 } },
    { "8 different",         16, 8, { 0x4e71, 0x7001, 0x2401, 0x4283, 0x4884, 0x4845, 0x5286, 0x48c4 } },
    { "SysInfo speed test",   8, 34, { 0x207c, 0x0003, 0x0000, 0x2028, 4, 0x4881, 0x48c1, 0x2028, 8,
			     0x223c, 0, 0x3039, 0x2028, 12, 0x4841, 0x6100, BSUB, 0xc141, 0x4281,
			     0x4480, 0xd080, 0xd281, 0xd080, 0xd281, 0x0680, 0, 0x3039, 0x0481, 0, 0x3039,
			     0x4e71, 0x4e71, 0x4e71, 0x4e71 } },
};

static void prepare (void)
{
    int i;

    for (i = 0; i < 16; i++)
	regs.regs[i] = 1;
    m68k_areg (&regs, 0) = BDATA;
    m68k_areg (&regs, 1) = BDATA + 64;
    m68k_areg (&regs, 6) = BDATA + 128;
    m68k_areg (&regs, 7) = BDATA + 4096;
    m68k_setpc (&regs, BCODE);
}

static unsigned long now (void)
{
    return cycle_state->end - cycle_state->budget;
}

void cpubench (void)
{
    FILE *f = fopen (BENCH_FILE, "w");
    struct cycle_state saved = regs.cyc;
    unsigned int t;
    int i, k;

    map_overlay (1);
    if (!f)
	return;
    fprintf (f, "%-30s %8s %8s %8s\n", "", "first", "ns/op", "MIPS");

    for (t = 0; t < sizeof tests / sizeof tests[0]; t++) {
	const struct test *p = &tests[t];
	uaecptr a = BCODE;
	unsigned long cycles, start;
	double ns[2];
	int ops = 0;

	for (i = 0; i < p->copies; i++) {
	    for (k = 0; k < p->n; k++) {
		uae_u16 w = p->op[k];
		if (w == BSUB && k && p->op[k - 1] == 0x6100)
		    w = BSUBR - a;
		else if (w == 0x6000)
		    w = 0x6002;
		put_word (a, w);
		a += 2;
		if (w == 0x6002 || w == 0x6702 || w == 0x6602) {
		    put_word (a, 0x4e71);
		    a += 2;
		}
	    }
	}
	put_word (a, 0x6000);
	put_word (a + 2, BCODE - (a + 2));
	put_word (BSUBR, 0x4e75);

	/* Once around, one by one, to count opcodes and cycles */
	regs.cyc.frozen = 0;
	regs.cyc.end    = 0x40000000;
	regs.cyc.budget = 0x40000000;
	prepare ();
	unset_special (&regs, ~0);
	set_special (&regs, SPCFLAG_NOCHAIN);
	start = now ();
	do {
	    uae_u32 opcode = get_iword (&regs, 0);
	    regs.cyc.budget -= (*cpufunctbl[opcode]) (opcode, &regs);
	    ops++;
	} while (m68k_getpc (&regs) != BCODE);
	cycles = now () - start;
	unset_special (&regs, ~0);

	ns[0] = ns[1] = 1e9;
	for (i = 0; i < 6; i++) {
	    frame_time_t t0, t1;
	    unsigned long done;
	    double x;

	    prepare ();
	    regs.cyc.end    = 0x40000000;
	    regs.cyc.budget = BRUN;
	    start = now ();
	    t0 = uae_gethrtime ();
	    do {
		uae_u32 opcode = get_iword (&regs, 0);
		regs.cyc.budget -= (*cpufunctbl[opcode]) (opcode, &regs);
	    } while (regs.cyc.budget > 0);
	    t1 = uae_gethrtime ();
	    done = now () - start;
	    x = (double) (uae_u32) (t1 - t0) / uae_gethrtimebase () * 1e9
		    / ((double) done / cycles * ops);
	    if (!i)
		ns[0] = x;		/* fills the caches */
	    else if (x < ns[1])
		ns[1] = x;
	}
	fprintf (f, "%-30s %8.1f %8.1f %8.1f  %d ops\n", p->name, ns[0], ns[1], 1000 / ns[1], ops);
	fflush (f);
    }

    fprintf (f, "\nregs %p table %p\n", (void *) &regs, (void *) cpufunctbl);
    for (i = 0; i < 17; i++) {
	static const uae_u16 o[17] = { 0x2028, 0xd080, 0xd281, 0x4e75, 0x6100, 0x223c, 0x4841, 0x48c1, 0x4881,
				       0x0680, 0x0481, 0xc141, 0x4281, 0x4480, 0x207c, 0x4e71, 0x7001 };
	fprintf (f, "%04x %p\n", o[i], (void *) cpufunctbl[o[i]]);
    }
    fclose (f);
    regs.cyc = saved;
}

#else
void cpubench (void) { }
#endif
