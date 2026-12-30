/*
 * What do the things an interpreter does cost on this PPC (or PPC JIT)?
 * Writes PROGDIR:ppcbench.txt. Runs for some seconds.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int u32;
#define NT 1024

static inline u32 tb (void) { u32 t; __asm__ __volatile__ ("mftb %0" : "=r" (t)); return t; }
static FILE *out;
static double tick_ns = 1000.0 / 54.0;

/* 1024 blocks: load the next address, go there. `near' ones are 16 bytes long,
 * `far' ones 160 bytes like a 68k opcode, `op' ones also do the work of one. */
__asm__ (
" .text\n .align 5\n"
" .globl chain_go\nchain_go:\n lwz 9,0(4)\n mtctr 9\n bctr\n"
" .globl chain_end\nchain_end:\n blr\n"
" .align 5\n .globl near_blocks\nnear_blocks:\n"
" .rept 1024\n lwzu 9,4(4)\n mtctr 9\n bctr\n nop\n .endr\n"
" .align 5\n .globl far_blocks\nfar_blocks:\n"
" .rept 1024\n lwzu 9,4(4)\n mtctr 9\n bctr\n .space 148\n .endr\n"
" .align 5\n .globl op_blocks\nop_blocks:\n"
" .rept 1024\n"
" lwz 10,136(5)\n lwz 7,124(5)\n lwz 6,48(5)\n lwz 8,52(5)\n addco. 6,6,8\n mfxer 8\n mfcr 10\n rlwimi 10,8,24,8,11\n"
" stw 10,112(5)\n stw 10,116(5)\n stw 6,48(5)\n cmpwi 1,7,0\n addi 7,7,2\n stw 7,124(5)\n bne 1,1f\n"
"1: lwz 10,0(5)\n addic. 8,10,-1024\n ble 2f\n"
"2: stw 8,0(5)\n lwzu 9,4(4)\n mtctr 9\n bctr\n .space 72\n .endr\n");
extern void chain_go (u32, u32 *);
extern char chain_end[], near_blocks[], far_blocks[], op_blocks[];

static void result (const char *name, u32 ticks, double n)
{
    double ns = ticks * tick_ns / n;
    fprintf (out, "%-44s %8.2f ns\n", name, ns);
    printf ("%-44s %8.2f ns\n", name, ns);
}

static u32 seq[8193];
static u32 regs[64];

static void chain (const char *name, char *blocks, int size, int targets)
{
    int i, r;
    u32 t, best = ~0u;
    char buf[80];

    srand (1);
    for (i = 0; i < 8192; i++)
	seq[i] = (u32) (blocks + (rand () >> 3) % targets * size);
    seq[8192] = (u32) chain_end;
    for (r = 0; r < 60; r++) {
	register u32 *r4 __asm__ ("r4") = seq;
	register u32 *r5 __asm__ ("r5") = regs;
	t = tb ();
	__asm__ __volatile__ ("bl chain_go" : "+r" (r4) : "r" (r5)
	    : "r3", "r0", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "lr", "ctr", "xer", "cr0", "cr1", "memory");
	t = tb () - t;
	if (t < best)
	    best = t;
    }
    sprintf (buf, "%s, %d targets", name, targets);
    result (buf, best, 8192);
}

static int __attribute__ ((noinline)) leaf (int x) { __asm__ __volatile__ (""); return x + 1; }
static int (*volatile leafp) (int) = leaf;

#define REP10(x) x x x x x x x x x x
#define LOOP(name, per, code) do { u32 t, best = ~0u; int i, r; \
    for (r = 0; r < 8; r++) { t = tb (); for (i = 0; i < 20000; i++) { code } t = tb () - t; if (t < best) best = t; } \
    result (name, best, 20000.0 * (per)); } while (0)

int main (void)
{
    static u32 mem[4];
    volatile u32 *m = mem;
    u32 x = 1, y = 2;
    char *big = malloc (4 << 20);
    int n;

    out = fopen ("PROGDIR:ppcbench.txt", "w");
    if (!out || !big)
	return 20;

    LOOP ("add (dependent)", 10, REP10 (__asm__ __volatile__ ("add %0,%0,%1" : "+r" (x) : "r" (y));));
    LOOP ("lwz+stw same address", 10, REP10 (__asm__ __volatile__ ("lwz %0,0(%1); stw %0,0(%1)" : "=&r" (y) : "b" (m) : "memory");));
    LOOP ("cmpwi + mfcr", 10, REP10 (__asm__ __volatile__ ("cmpwi %1,0; mfcr %0" : "=r" (x) : "r" (y) : "cr0");));
    LOOP ("addco. + mfxer + mfcr + rlwimi", 10, REP10 (__asm__ __volatile__ ("addco. %0,%0,%1; mfxer 9; mfcr 10; rlwimi 10,9,24,8,11" : "+r" (x) : "r" (y) : "r9", "r10", "cr0", "xer");));
    LOOP ("addco. + mcrxr cr1 + mfcr", 10, REP10 (__asm__ __volatile__ ("addco. %0,%0,%1; mcrxr cr1; mfcr 10" : "+r" (x) : "r" (y) : "r10", "cr0", "cr1", "xer");));
    LOOP ("mftb", 10, REP10 (__asm__ __volatile__ ("mftb %0" : "=r" (x));));
    LOOP ("bl + blr", 10, REP10 (x = leaf (x);));
    LOOP ("bctrl + blr", 10, REP10 (x = leafp (x);));
    LOOP ("save and restore r14-r31 (stmw, lmw)", 1, { register u32 *b9 __asm__ ("r9") = regs; __asm__ __volatile__ ("stmw 14,0(%0); lmw 14,0(%0)" : : "b" (b9) : "memory"); });

    for (n = 4; n <= NT; n *= 4)
	chain ("jump chain, near", near_blocks, 16, n);
    for (n = 4; n <= NT; n *= 4)
	chain ("jump chain, 160 bytes apart", far_blocks, 160, n);
    for (n = 4; n <= NT; n *= 4)
	chain ("jump chain with work of ADD.L", op_blocks, 160, n);

    for (n = 16 << 10; n <= 4 << 20; n *= 4) {
	char buf[60];
	u32 t; int i, r; volatile u32 *p = (u32 *) big; u32 s = 0;
	for (r = 0; r < 2; r++) {
	    t = tb ();
	    for (i = 0; i < 100000; i++)
		s += p[((u32) i * 2654435761u >> 4) % (n / 4)];
	    t = tb () - t;
	}
	sprintf (buf, "random read, %d KB", n >> 10);
	result (buf, t, 100000);
	x += s;
    }
    fprintf (out, "(%u)\n", x + y);
    fclose (out);
    return 0;
}
