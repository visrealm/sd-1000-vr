# SD-1000-VR

A Sega SC-3000 / SG-1000 flash multicart on a Raspberry Pi Pico clone, with a new menu, a USB link to
the PC that works while the cart is in a running console, and Sega mapper ROMs of up to 1M. With a
[PICO9918](https://github.com/visrealm/pico9918) as the VDP, it runs Master System games too.

SD-1000-VR is a fork of [SD-1000](https://github.com/aotta/SD-1000) by Andrea Ottaviani (aotta). It
replaces the firmware and the menu only, and brings over the firmware and menu of its sister project
[PiCOLECO-VR](https://github.com/visrealm/picoleco-vr), the same idea for the ColecoVision.

**This firmware is for the original SD-1000 hardware.** If you already have an SD-1000 cart, it is a
firmware update: nothing on the cart changes, and the console needs no changes either. A PICO9918 or
an F18A is put to use when it is there, and neither is required.

So far it has been tested on an SC-3000H only.

| | |
|---|---|
| ![Title screen](Pictures/vr/title.png) | ![The menu in 80x48](Pictures/vr/menu-80x48.png) |
| Title screen | The menu in 80x48 on a PICO9918, with the details panel |
| ![The menu in 40x24](Pictures/vr/menu-40x24.png) | ![The PC control panel](Pictures/vr/gui.png) |
| The menu in 40x24 (`columns=40`, `rows=24`) | `tools/sd1000_gui.py`, the PC control panel |

![The cart](Pictures/sega0.jpg)

The cart (photo from the original project)

## What is different from SD-1000

* **USB while in the console.** The cart is a 15 MB drive and a serial port on the PC at the same time,
  with the console powered and running. No more pulling the cart to change its ROMs.
* **Control from the PC**: upload a ROM into RAM and run it, start a stored ROM, reset the console,
  return to the menu. There is a command line tool and a small window for it.
* **A new menu**: folders, long file names, a details panel, free space, and live updates when the PC
  changes the files. 80x48 text on a PICO9918, 80x24 on an F18A, 40x24 on a TMS9918A/9928A.
* **Sega mapper ROMs**: up to 192K straight from the Pico's memory, and up to 1M partly from flash
  (see below).
* **Master System games** (`.sms`), on a console with a PICO9918 set to be a Master System's VDP. The
  cart has the RAM, the mapper and the V counter they need, and the menu says what is missing if the VDP
  can't show them. See [Master System ROMs](#master-system-roms).
* **Settings** in a text file on the cart, including keys that start a ROM directly.
* **PICO9918 aware**: the menu resets a PICO9918 to its configured state, and locks it again before a
  game starts, so every game sees the VDP as the PICO9918 is configured (a V9938 or Master System base
  included).

## Hardware

The hardware is the original SD-1000 cart, unchanged. Build it as described in the
[original project](https://github.com/aotta/SD-1000): the KiCad project and gerbers are in `PCB`. You
need the PCB, a diode, a push button and the Pico clone. The jumper for 5V to B3 must be left open.

**The Pico must be the "purple" clone with 16 MB of flash.** Its pinout is not that of an original
Raspberry Pi Pico. Fitting an original Pico may damage your hardware.

About USB in a powered console: the original project warns against connecting the Pico to a PC while
the cart is in a powered console. This fork is built to be used exactly that way, on the original PCB
with its diode, and has been without trouble. I see no risk in it, but see the disclaimer below.

## Disclaimer

This is a hobby project, provided as it is, with no warranty of any kind. You build and use it at your
own risk. Neither the author of this fork nor the author of the original project accepts
responsibility for damage to your console, your PC, your cart or anything else, however it is caused.
See `LICENSE` for the terms.

## Installing the firmware

Get the `.uf2` file from the [latest release](https://github.com/visrealm/sd-1000-vr/releases/latest). Hold
the button on the Pico while connecting it to the PC, and copy the `.uf2` file onto the drive that
appears. If the cart already runs SD-1000-VR, `sd1000.py bootsel` puts it in that mode without the button.

Firmware files are published on the repository's Releases page, not kept in the repository. Between
releases, the `firmware-linux` artifact of the latest run under Actions is a current build, or build
it yourself (see below).

A new cart formats its storage the first time it is connected to a PC. Storage that already holds
data is never formatted unasked: if the cart cannot read it, `sd1000.py info` reports
`storage=damaged` and the files are left alone until you run `sd1000.py format`. Keep a copy of your
ROMs all the same.

## Using the cart

Connect the cart to the PC and copy ROMs onto the `SD-1000-VR` drive, in folders if you like. Files
ending in `.sg`, `.sc`, `.rom`, `.bin` or `.sms` are listed. A folder shows up to 99 entries.

In the menu:

| Control | Does |
|---|---|
| Up, down | move the selection |
| Left, right | previous, next page |
| Either button | open the folder or start the ROM |
| A key given a ROM in `SD1000.CFG` | start that ROM |

`..` at the top of a folder goes back up. With 80 columns the list shows the size and the type of each
ROM. Entries are dimmed when they cannot run, such as a ROM too big for the cart, or a Master System game
the VDP can't show. A `*` after the size marks a ROM that runs partly from flash (see below). With 48
rows a panel below the list describes the selected file: exact size, type and bank count, and CRC32.

The title bar shows a USB symbol while a PC is connected. The button on the cart restarts it and
returns to the same folder and entry. That position is kept through a reset, not through power off.

While a game runs the drive reads as empty, because the game then owns the memory the filesystem needs.
It returns with the menu.

## Settings: SD1000.CFG

A text file in the root of the drive, one setting to a line. All of it is optional. It takes effect
the next time the menu starts.

    columns=40          40 column menu, even on an F18A or PICO9918
    rows=24             80x24 on a PICO9918 that could show 80x48
    title=off           no title screen
    extensions=off      list names without .sg, .sc, .rom, .bin, .sms
    big_roms=off        do not run Sega mapper ROMs over 192K (see below)
    key1=Games/x.sg     the 1 key starts that ROM; key0 to key9 are available

These are the number keys of the SC-3000's keyboard (or an SG-1000's SK-1100). A key with a ROM
works from the title screen and from the menu. Held down at power on, it starts the
ROM as soon as the cart is up. Lines that are not settings are ignored, so `#` can start a comment.

### ROMs over 192K

The method is from [mvancopp1's fork](https://github.com/mvancopp1/PiCOLECO) of PiCOLECO.

On unless `big_roms=off` is set. ROMs up to 192K run entirely from the Pico's memory. A bigger Sega
mapper ROM, up to 1M, has 176K of it (11 pages) in memory, the first ones in a `.sg` ROM, and the rest
read from the flash chip while it runs, with the flash chip at 120 MHz, faster than the firmware
otherwise runs it.

There is a limit that comes from the console: the SC-3000 and SG-1000 give a cartridge no wait states,
and a flash read is too slow for the Z80's opcode fetches. **A page read from flash can hold data
(graphics, sound, levels) but not code that runs from it.** Most big ROMs keep their code in the low
pages and switch the upper ones in for data, and those work. One that runs code from a page above the
first 11 will crash. (For `.sms` files the cart chooses the pages, see below.)

### Master System ROMs

A file ending in `.sms` runs with the Master System's 8K of RAM, its mapper, and its V counter (port
`$7E`), which the cart answers itself. The picture is up to the VDP: nearly every Master System game
needs Mode 4, which a TMS9918A or F18A does not have. A PICO9918 has it from firmware v2.0 (in
pre-release as this is written), with the Master System chosen as its base VDP. Games that lean on
interrupts, such as OutRun, run slowly if it lacks the `/INT` fix of v1.3.2, as v2.0.0 alpha 3 does.

The menu checks for that: with any other VDP, older firmware or another base VDP, `.sms` files are dimmed,
and starting one says what is missing. It can be run anyway, as a few games use only TMS9918A modes.

ROMs up to 176K run from the Pico's memory. In bigger ones only 11 pages fit there, and only those can
run code, as described above. For these games the cart looks through the ROM as it loads it, and keeps
the pages which look like code in memory, wherever they are. In an emulator that found the right ones
for all 84 games tried, but one that runs code from more than 11 pages will crash.

RAM in the cartridge, for saved games, is not supported, and the V counter is an NTSC one.

Many of these games disturb the SC-3000's keyboard port, looking for a sound chip or the keyboard
itself, and then can't read the joysticks. Many also set up Master System ports which the SC-3000's
sound chip answers, and make a noise before the title screen. The cart takes those writes out as it
loads a game. The file on the cart is not changed.

## From the PC

`tools/sd1000.py` talks to the cart over its serial port. It needs Python 3 and
`pip install pyserial`, and finds the port by itself.

    sd1000.py run game.sg             upload into the cart's RAM and start it (up to 192K; nothing is stored)
    sd1000.py run game.sms --mapper sms   the same for a Master System ROM (up to 176K)
    sd1000.py launch NAME             start a ROM stored on the cart
    sd1000.py reset                   restart the running game, or the menu
    sd1000.py menu                    back to the menu
    sd1000.py put game.sg [NAME]      store a file on the cart (the menu must be showing)
    sd1000.py ls [DIR]                list files
    sd1000.py get NAME                print a small text file, such as SD1000.CFG
    sd1000.py rm NAME                 delete a file
    sd1000.py format                  erase the storage and start empty (asks first)
    sd1000.py info                    state, console hardware, timings, memory
    sd1000.py reboot | bootsel        restart the Pico, or put it in UF2 mode

Paths on the cart are written without a leading slash: `launch Games/x.sg`. The protocol is plain
text lines, so a terminal program works as well.

`tools/sd1000_gui.py` is a window onto the same commands. It shows the cart's state and the console's
hardware, browses the stored ROMs, uploads and deletes, edits the settings, and can run a ROM from the
PC again each time the file changes, which suits an edit, build, test loop. With
`pip install tkinterdnd2` it also takes files dragged onto it: on the run box to run a ROM, on the list
to store files in the folder shown.

How a reset from the PC works: the cart has no reset line to the console. It "parks" the Z80 on a few
bytes of code that turn the screen and sound off and loop, swaps the ROM, then restarts the console
through the cartridge port.

## Building

The firmware is in `Source/VSCode/VSC-SD-1000` and builds with pico-sdk 2.2.0 and the Arm GNU
toolchain:

    cmake -S Source/VSCode/VSC-SD-1000 -B build -G Ninja -DPICO_SDK_FETCH_FROM_GIT=ON -DPICO_SDK_FETCH_FROM_GIT_TAG=2.2.0
    cmake --build build

The result is `build/SD1000_cart.uf2`. Add `-DPICOLECO_DIAG=ON` for extra bench commands over USB
(`boottrace`, `parktest`, `flashtest`, `fakeconsole`); they cost memory and are left out by default.

The menu is an SG-1000 program, `Source/CVBasic/menu.bas`. Its compiled form is committed as
`menu_rom.h`, so the firmware builds without CVBasic. After changing the menu, compile it again with
the [visrealm fork of CVBasic](https://github.com/visrealm/CVBasic) and
[gasm80](https://github.com/visrealm/gasm80):

    python tools/mkmenu.py <folder with cvbasic and gasm80> [<CVBasic library folder>]

The title screen is `Source/CVBasic/title.bas`, drawn by `tools/mktitle.py` (it needs Pillow,
`pip install pillow`, and takes its font from the CVBasic prologue):

    python tools/mktitle.py SD-1000 "SC-3000 / SG-1000 multicart" <CVBasic library folder>/cvbasic_prologue.asm Source/CVBasic/title.bas [preview.png]

Memory: the bottom 192K of the Pico's RAM holds the ROM, the top 64K all of the firmware's code (so
that nothing but the game's own pages ever reads the flash while a game runs), and the loops that serve
the console's bus run from the 8K of scratch RAM (see `memmap_sd1000.ld`). Pages of big ROMs are served
by a hand-written loop, `serve_flash.S`. The protocol between the firmware and the menu is described
under MENU PROTOCOL in `sega_cart.c`.

## Credits

* **Andrea Ottaviani (aotta)** for [SD-1000](https://github.com/aotta/SD-1000): the hardware, the
  original firmware and menu.
* **Robin Edwards** for [A8PicoCart](https://github.com/robinhedwards/A8PicoCart), the source of the
  flash filesystem and USB drive code.
* **Oscar Toledo G.** for [CVBasic](https://nanochess.org/), in which the menu is written.
* **Fabio (fabiodl)**, who helped aotta through some tricky steps of the original.
* **mvancopp1**, whose [fork](https://github.com/mvancopp1/PiCOLECO) of PiCOLECO showed how to run
  ROMs too big for the Pico's memory: straight from flash, through a table of where each piece of
  the file is.

![ScreenShot](https://raw.githubusercontent.com/aotta/SD-1000/main/Pictures/sega2.jpg)
![ScreenShot](https://raw.githubusercontent.com/aotta/SD-1000/main/Pictures/sega4.jpg)
