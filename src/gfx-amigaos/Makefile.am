# Modified for WarpUAE, 2026-12-30. See the git log or CHANGES-WarpUAE.
AM_CPPFLAGS  = @UAE_CPPFLAGS@
AM_CPPFLAGS += -I$(top_srcdir)/src/include -I$(top_builddir)/src -I$(top_srcdir)/src
AM_CFLAGS    = @UAE_CFLAGS@

noinst_LIBRARIES = libgfxdep.a

libgfxdep_a_SOURCES = ami-win.c ami-appw.c ami-view.c ami-rtg.c ami-input.c ami-png.c

noinst_HEADERS = gfx.h ami-view.h ami-input.h
