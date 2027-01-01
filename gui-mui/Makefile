# 68k program. Needs m68k-amigaos-gcc and the MUI 3.8 developer files with
# inline/muimaster.h for gcc (fd2pragma --special 40).
CC      = m68k-amigaos-gcc
MUI     = /opt/mui/include
# C headers of the AHI developer archive
AHI     = /opt/ahi/Developer/Include/C
CFLAGS  = -O2 -m68020 -noixemul -fomit-frame-pointer -Wall -fno-strict-aliasing -Wno-pointer-sign -I$(MUI) -I$(AHI) -I../src/od-amiga

# What the E-UAE build supports: HAVE_SOUND, HAVE_AGA, HAVE_AUTOCONFIG
DEFS    = -DHAVE_SOUND=1 -DHAVE_AGA=1 -DHAVE_AUTOCONFIG=1

uaegui: uaegui.c icons.h ../src/od-amiga/guiport.h
	$(CC) $(CFLAGS) $(DEFS) -s -o $@ uaegui.c

icons.h: mkicons.py
	python3 mkicons.py > $@

clean:
	rm -f uaegui
