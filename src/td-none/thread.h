/* Modified for WarpUAE, 2026-12-29. See the git log or CHANGES-WarpUAE. */
 /*
  * UAE - The Un*x Amiga Emulator
  *
  * Generic thread support doesn't exist.
  *
  * Copyright 1997 Bernd Schmidt
  */

#undef SUPPORT_PENGUINS
#undef SUPPORT_THREADS

typedef int uae_sem_t;
#define uae_sem_init(a,b,c)
#define uae_sem_destroy(a)
#define uae_sem_post(a)
#define uae_sem_wait(a)
#define uae_sem_trywait(a) 0
#define uae_sem_getvalue(a,b) 0

/*
 * There is only one thread, so a pipe is a mere queue. It grows when it is full,
 * and must not be read when it is empty.
 */
typedef union {
    int     i;
    uae_u32 u32;
    void   *pv;
} uae_pt;

typedef struct {
    uae_pt *data;
    int     size, rdp, wrp;
} smp_comm_pipe;

STATIC_INLINE void init_comm_pipe (smp_comm_pipe *p, int size, int chunks)
{
    p->size = size;
    p->data = malloc (size * sizeof (uae_pt));
    p->rdp  = p->wrp = 0;
}

STATIC_INLINE int comm_pipe_has_data (smp_comm_pipe *p)
{
    return p->rdp != p->wrp;
}

STATIC_INLINE void write_comm_pipe_pt (smp_comm_pipe *p, uae_pt data, int no_buffer)
{
    int next = (p->wrp + 1) % p->size, i, n;

    if (next == p->rdp) {
	uae_pt *bigger = malloc (2 * p->size * sizeof (uae_pt));
	for (i = p->rdp, n = 0; i != p->wrp; i = (i + 1) % p->size)
	    bigger[n++] = p->data[i];
	free (p->data);
	p->data  = bigger;
	p->size *= 2;
	p->rdp   = 0;
	p->wrp   = n;
	next     = n + 1;
    }
    p->data[p->wrp] = data;
    p->wrp = next;
}

STATIC_INLINE uae_pt read_comm_pipe_pt_blocking (smp_comm_pipe *p)
{
    uae_pt data = p->data[p->rdp];

    p->rdp = (p->rdp + 1) % p->size;
    return data;
}

STATIC_INLINE void write_comm_pipe_int (smp_comm_pipe *p, int data, int no_buffer)
{
    uae_pt foo;
    foo.i = data;
    write_comm_pipe_pt (p, foo, no_buffer);
}
STATIC_INLINE void write_comm_pipe_u32 (smp_comm_pipe *p, int data, int no_buffer)
{
    uae_pt foo;
    foo.u32 = data;
    write_comm_pipe_pt (p, foo, no_buffer);
}
STATIC_INLINE int read_comm_pipe_int_blocking (smp_comm_pipe *p)
{
    uae_pt foo = read_comm_pipe_pt_blocking (p);
    return foo.i;
}
STATIC_INLINE uae_u32 read_comm_pipe_u32_blocking (smp_comm_pipe *p)
{
    uae_pt foo = read_comm_pipe_pt_blocking (p);
    return foo.u32;
}

typedef int uae_thread_id;
