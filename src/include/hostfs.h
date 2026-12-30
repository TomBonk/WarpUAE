 /*
  * E-UAE - The portable Amiga emulator
  *
  * File access for directories as hard disks and for hardfiles, on top of the
  * host's dos.library. Each OS call is expensive for a PPC program (it is a
  * task switch), so everything here is meant to do with few of them.
  */
#ifndef EUAE_HOSTFS_H
#define EUAE_HOSTFS_H

#ifdef UAE_HOSTFS

struct hf_info {
    char    *name;		/* as it is on the disk */
    char    *comment;		/* never NULL */
    int      dir;
    uae_u32  protection;
    uae_u32  size;
    uae_u32  blocks;
    long     days, mins, ticks;
};

/* The error of the last call that failed, an AmigaDOS code */
extern int hf_error;

/* Information about a file or directory, 0 if there is none. It stays valid
 * until the next hf_xxx() call. */
extern const struct hf_info *hf_examine (const char *path);

/* Calls func for each entry of a directory, which must not have changed it */
extern int hf_list (const char *path, void (*func) (void *arg, const char *name), void *arg);

extern int hf_open (const char *path, int flags, int mode);
extern int hf_close (int fd);
extern int hf_read (int fd, void *buffer, int len);
extern int hf_write (int fd, const void *buffer, int len);
extern int hf_lseek (int fd, int offset, int whence);
extern int hf_set_size (int fd, int size);

extern int hf_mkdir (const char *path);
extern int hf_delete (const char *path);
extern int hf_rename (const char *from, const char *to);
extern int hf_set_protection (const char *path, uae_u32 protection);
extern int hf_set_comment (const char *path, const char *comment);
extern int hf_set_date (const char *path, long days, long mins, long ticks);
extern int hf_is_readonly (const char *path);

/* The time in ticks. This is also called before the emulator's timer runs. */
#ifndef HF_SECOND
# define HF_SECOND ((uae_u32) machdep_gethrtimebase ())
#endif
#define NOW() ((uae_u32) read_processor_time ())

/* Writes out what is still in memory */
extern void hf_flush (void);
extern void hdf_flush (void);
/* No file must stay open when the program ends, the OS does not close them */
extern void hf_close_all (void);
extern void hdf_close_all (void);
/* The same, when it is time to. To be called once per frame. */
extern void hf_poll (void);
extern void hdf_poll (void);

#endif

#endif
