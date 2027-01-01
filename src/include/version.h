/* Modified for WarpUAE, 2026-12-30. See the git log or CHANGES-WarpUAE. */
/*
 * E-UAE - The portable Amiga Emulator
 *
 * Version/revision info.
 *
 * (c) 2006 Richard Drummond
 */

#ifndef EUAE_VERSION_H
#define EUAE_VERSION_H

#include "sysconfig.h"

#define UAEMAJOR   UAE_VERSION_MAJOR
#define UAEMINOR   UAE_VERSION_MINOR
#define UAESUBREV  UAE_VERSION_REVISION

#define UAEVERSION (256*65536L*UAEMAJOR + 65536L*UAEMINOR + UAESUBREV)

#ifdef PACKAGE_NAME
# define UAE_NAME PACKAGE_NAME
#else
# define UAE_NAME "E-UAE"
#endif

/* The numbers above are those of the E-UAE which this is based on. Config files, saved
 * states and programs in the emulated Amiga see them. */
#ifdef PACKAGE_STRING
# define UAE_VERSION_STRING PACKAGE_STRING
#else
# define UAE_VERSION_STRING UAE_NAME " " UAE_VERSION
#endif

#endif
