 /*
  * E-UAE - The portable Amiga emulator
  *
  * Names and attributes of files for directories as hard disks, on an Amiga.
  * This replaces fsdb.c and fsdb_unix.c: the host stores all protection bits and
  * comments itself, so there is no _UAEFSDB.___ file.
  */
#include "sysconfig.h"
#include "sysdeps.h"

#include "options.h"
#include "fsdb.h"
#include "filesys.h"
#include "hostfs.h"

int dos_errno (void)
{
    return hf_error;
}

/* Names we don't want to see: of the database other UAEs make */
int fsdb_name_invalid (const char *n)
{
    return strcasecmp (n, "_UAEFSDB.___") == 0 || !*n;
}

int fsdb_exists (char *nname)
{
    return hf_examine (nname) != 0;
}

char *nname_begin (char *nname)
{
    char *p = nname + strlen (nname);

    while (p > nname && p[-1] != '/' && p[-1] != ':')
	p--;
    return p;
}

/* The name REL in the directory DIRNAME as it is on the disk: REL if it is the
 * same, else a copy. 0 if there is no such file. */
char *fsdb_search_dir (const char *dirname, char *rel)
{
    char *path = build_nname (dirname, rel);
    const struct hf_info *info = hf_examine (path);

    free (path);
    if (!info)
	return 0;
    /* A link may have another name than its target */
    if (strcmp (info->name, rel) == 0 || strcasecmp (info->name, rel) != 0)
	return rel;
    return my_strdup (info->name);
}

int fsdb_fill_file_attrs (a_inode *base, a_inode *aino)
{
    const struct hf_info *info = hf_examine (aino->nname);

    if (!info)
	return 0;
    aino->dir          = info->dir;
    aino->amigaos_mode = info->protection;
    free (aino->comment);
    aino->comment      = info->comment[0] ? my_strdup (info->comment) : 0;
    return 1;
}

int fsdb_set_file_attrs (a_inode *aino)
{
    const struct hf_info *info = hf_examine (aino->nname);
    const char *comment = aino->comment ? aino->comment : "";
    uae_u32 mode = aino->amigaos_mode & 255;
    int same_comment;

    if (!info)
	return hf_error;
    same_comment = strcmp (info->comment, comment) == 0;
    if (info->protection != mode && hf_set_protection (aino->nname, mode))
	return hf_error;
    if (!same_comment && hf_set_comment (aino->nname, comment))
	return hf_error;
    return 0;
}

int fsdb_mode_representable_p (const a_inode *aino)
{
    return 1;
}

int filesys_is_readonly (const char *path)
{
    return hf_is_readonly (path);
}

/* There is no database */
void fsdb_clean_dir (a_inode *dir) { }
void fsdb_dir_writeback (a_inode *dir) { }
a_inode *fsdb_lookup_aino_aname (a_inode *base, const char *aname) { return 0; }
a_inode *fsdb_lookup_aino_nname (a_inode *base, const char *nname) { return 0; }
int fsdb_used_as_nname (a_inode *base, const char *nname) { return 0; }

char *fsdb_create_unique_nname (a_inode *base, const char *suggestion)
{
    return build_nname (base->nname, suggestion);
}
