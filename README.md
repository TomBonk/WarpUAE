# WarpUAE 0.8.2

An Amiga emulator for WarpOS, made for the PiStorm with Emu68 and its PowerPC emulation.
It is based on [E-UAE](https://github.com/salass00/e-uae) 1.0.0 (commit `a686c48`), with parts from WinUAE.

Developed with the help of Claude (Anthropic).

## Features

* 68000 to 68060, 68882, optional MMU
* OCS, ECS and AGA; optional cycle-exact mode (68020 and 68030 from their manuals, 68040 and 68060 approximate)
* Hardfiles (also over 2 GB, in several files), directories as disks, Zorro II and III Fast RAM
* Picasso96 graphics card (`uaegfx`)
* CD32 and CDTV, CD images (ISO, BIN/CUE)
* AHI sound with a selectable mode, own screen or window, scaling, scanlines
* Joysticks and game pads through `lowlevel.library`, also USB pads which Neptune or Poseidon provides there
* Saved states, HRTMon and Action Replay cartridges, disk swapper
* MUI settings program: press Right Alt + Help to open it while the emulator is running

## Requirements

* PiStorm with Emu68 26 or newer and `dtoverlay=ppc`, WarpOS (`powerpc.library`)
* RTG (Picasso96 or CyberGraphX) with a screen of 15 bits or more
* MUI 3.8 for the settings program, AHI for sound
* A Kickstart ROM image. None is included.

## Building

The emulator needs `ppc-warpos-gcc` in `/gg`, on a Linux x86-64 host:

    ./build-warpos.sh --disable-jit

The result is `../build-warpos/src/uae`. The 68k program `gui-mui/uaegui` is built with
`m68k-amigaos-gcc` and `make` in its directory; it also needs the MUI and AHI developer files.
Both programs belong in the same drawer. Details: [docs/README.warpos](docs/README.warpos).

## Status

Work in progress.

## Missing

Compared with E-UAE:

* PowerPC JIT
* Network (`bsdsocket.library`)
* IPF disk images
* Real serial port
* Real parallel port and printer
* Physical CD drives and SCSI devices
* ARexx port

## Credits and licence

UAE by Bernd Schmidt, E-UAE by Richard Drummond, the PowerPC JIT of E-UAE 1.0.0 by Almos Rajnai (not used here),
WinUAE by Toni Wilen, and all their contributors. Scanlines and screen size by z00p. The original texts are in `README`, `README_original` and
`CHANGES_original`; the changes of WarpUAE are listed in `CHANGES-WarpUAE`.

GNU General Public License, version 2: see [COPYING](COPYING).
