# arqJAG

An emulator for the Atari Jaguar and the Jaguar CD, built for ARM and x86 handhelds. It is one of
the Arqulation emulators and is laid out as they are: the machine in `src/`, a libretro core in
`libretro/`, the standalone app named by `app.cmake`, and the shared code (`arqulators/`, a git
submodule) for the code generators, the disc reader, the libretro pieces and the app.

It is new. What has been checked, and how, is in the table below; what has not been is said just
as plainly. `docs/OPEN-QUESTIONS.md` lists every place where the sources disagree or where a choice
was made without one, and `docs/ROADMAP.md` what is left to do.

## The machine

| Part | How it is done |
|---|---|
| 68000 | Arqulators' shared 68000 (`cpu/m68k`, the one arqGEN runs on), built in `src/cpu.c` with the Jaguar's bus |
| Graphics processor (Tom) and sound processor (Jerry) | One RISC core, `src/risc.inc`, built twice (`gpu.c`, `dsp.c`) with each chip's memory and its own few instructions. An interpreter that counts each instruction's clock ticks, and a recompiler (`src/riscjit.inc`) written with Arqulators' `emit/`, so it runs on 64-bit ARM and x86-64, and on 32-bit ARM (ARMv7) through `src/a32a64.h`. Where the host gives no memory for code, a faster loop (`src/riscplain.inc`) takes the interpreter's place, with the same results |
| Object processor | Bitmap and scaled bitmap objects at 1 to 24 bits a pixel, branch, stop and graphics processor objects, drawn a line at a time into the two line buffers |
| Blitter | One loop that every pixel can go through: both address generators, the logic function, pattern and source data, bit and data comparators, Z buffer, Gouraud shading, clipping. A fill with the pattern or a copy with nothing to test, along a row of the RAM, has a loop of its own that writes the same pixels |
| Video | Tom's timing registers set the picture's size and rate; CRY, RGB16, mixed and 24-bit modes |
| Jerry | Both timers, the serial sound port to two 16-bit DACs, the controllers, the cartridge's EEPROM |
| CD unit | Butch's registers, the drive's commands, the table of contents with its sessions, data and sound through the FIFO and the serial port. The unit's own ROM reads a disc, checks its signature and starts it. Its save memory. Discs from an .m3u list, swapped with the lid open (what the lid does is a guess). Not there yet: the subcode, seek times |

Three modes, as in the other Arqulation emulators. **Exact** steps the 68000 and both RISC
processors a clock tick at a time. **Balanced** lets each run 64 ticks before the others catch up.
Both run the RISC processors as recompiled code that ends each turn at the instruction the
interpreter would, so it gives the same pictures and sound as interpreting them, faster. **Fast**
lets that code run on to the end of a block and passes over waits, 512 ticks at a time, and 64 at a time for a
while after the 68000 writes to either of them, so that one reads what the 68000 left for it before
the 68000 changes it. All three are deterministic, and a state saved in one loads in the others.

**CPU Emulation** chooses how the two RISC processors are run, on every platform and while a game runs.
The recompiler turns their code into the host's own. The block interpreter (`src/riscplain.inc`) works
each instruction out once and passes over waits, without generated code; it is what the recompiler falls
back on where a system doesn't allow that (iOS, tvOS). The interpreter runs
them an instruction at a time and is the slowest. In Balanced and Exact all three give the same results. In
Fast the recompiler ends its turns elsewhere than the other two, so a game may run slightly differently:
netplay players use the same one there. Save states move between them.

## Status

Everything below was run with no one at the controls: a program is started and left alone, and
what is on the screen afterwards is looked at. Nothing has been played by hand, sound has not been
listened to. The ARM machines used are a Raspberry Pi 5 and two handhelds, an Anbernic RG353M and a
Retroid Pocket Nova; an AMD mini PC is the second x86-64 machine.

| Check | Result |
|---|---|
| 93 cartridge images (the released library with its betas, prototypes and demos), 25 seconds each, started without the boot ROM | 83 show a picture at the end, the same 83 in Balanced and in Fast. Of the other 10: 3 show a screen of their own text and wait there for a button, and go on when one is pressed (into play, to a title and a race, to the next screen); 4 show pictures before and after it (the end falls on a fade); 2 take about 70 seconds to show their first; and 1 is a development image whose own start code calls routines the image holds only as FFFF bytes (the boot ROM turns it away with its red screen) |
| The same 93 for 4,000 frames (about 67 seconds), in Balanced and in Fast, looking only at where each processor is at the end | Each in code of its own but for the development image's |
| The boot ROM | Runs to its end and starts a cartridge |
| The CD unit with its own ROM, 28 disc images (cue and bin), 50 seconds each, through the libretro core | The ROM reads, checks and starts every one; all 28 show their own logos, videos or title screens |
| The same 28 discs as CHD images (made with chdman 0.285), 50 seconds each, through the libretro core | The same pictures as from their cue sheets, all 28. Such a CHD doesn't say where the second session begins; the core takes the track whose header is the one the CD unit's ROM looks for |
| An aftermarket set on the Retroid Pocket Nova: 434 images (192 cartridge images, 186 of the same again without their first 8 KB, and 29 `.abs`, 21 `.cof` and 6 JagServer programs), 25 seconds each, started without the boot ROM | 331 show a picture at the end, the same 331 in Balanced and in Fast. Of the other 103: 68 are 34 ports, in both forms, that test for a GameDrive's page register and start over without it (`docs/OPEN-QUESTIONS.md`, 42). With the register made, the same run in Balanced shows a picture at the end for 65 more files than before (399 against 334, counting a picture with more than 5,000 bytes not zero): those ports in both forms, but for one image without its first 8 KB that is still blank at the end. Of the rest, 2 are a demo looking for a Skunkboard (43); 2 are images without their first 8 KB that can't say how they start (40); and 31 are 14 programs not yet looked into, most showing a few colours at the end |
| `riscfuzz`: the recompiler against the interpreter, on random programs with random interrupts, comparing the whole machine after each stretch; half the rounds run it as Fast does and half as Exact and Balanced do (each turn to end at the same instruction as the interpreter) | 8,000 rounds on a Retroid Pocket Nova and 6,000 on x86-64 with no difference after the last change to the code; 40,000 rounds earlier |
| `riscfuzz`, its second half: the interpreter's faster loop against the interpreter, half the rounds with the RAM full of small waits | 8,000 rounds on 64-bit ARM with GCC 10 and 12 and on a Mac, 6,000 on x86-64 under emulation, with no difference. 17 faults put into the loop on purpose were all found |
| The faster loop on cartridges (`jagrun -I 3`) | 50 cartridges over 3,600 frames in all three modes: every frame's picture, sound and RAM as the interpreter has them, and both processors' registers and clocks. 78 million waits passed over, each also gone round an instruction at a time, with no difference |
| The 64-bit ARM build, on a Raspberry Pi 5 and an RG353M handheld | `riscfuzz`: 2,000 rounds (3.4 million clock ticks) with no difference, and 6,000 more under qemu. Eight cartridges over 900 frames in all three modes, and 18 more over 600 frames in Balanced and Fast under qemu: every run the same picture and sound as the x86-64 build, on both machines. The libretro core with the CD unit's ROM, three discs over 3,000 frames: the same pictures as on x86-64, on both. `riscfuzz` on the handheld: 2,000 rounds with no difference |
| The 64-bit ARM build on a Retroid Pocket Nova | All 93 cartridges over 1,500 frames in Balanced and Fast: every run the same picture and sound as x86-64. Three discs through the libretro core over 3,000 frames: the same pictures. `riscfuzz`: 2,000 rounds with no difference |
| The cartridge's EEPROM (the save) | 56 of the 93 read it in their first 25 seconds and 39 write it (a blank one is a first start). Started again with what they wrote, each reads it back, and none changes it |
| Larger EEPROMs, on the Nova | The nine aftermarket programs known to have a 93C66 or 93C86 get it in every file form, and an unknown one that clocks a longer address after unlocking gets it too. Those that save in their first 4,000 frames write and, started again, read back what they wrote |
| Two consoles linked by `jagrun -L`, and by the libretro core's Link Cable between two cores | Two two-player link games: both connect and play on to the end of the run (two and a half minutes for one, 40 seconds for the other) at every delay tried, from a quarter frame to two frames in jagrun, in Fast and in Balanced, and at 8, 17 and 33 ms through the core. Through the core, one player's console stopped for six seconds mid-game, and both games went on |
| Saving and loading a state every 60 frames | The same picture and sound as without, over 600 frames of 24 cartridges, in all three modes |
| Exact against Balanced | Not the same frame for frame on cartridges: of four tried over 400 frames, one was. Exact has not been run over the whole library |

Not run: the retail library in its other file forms, and anything past the first minute or two of
a program.

Speed, on one core, in frames a second (the console shows 60), with no picture shown or sound
played:

| Machine | Stretch timed | Exact | Balanced | Fast |
|---|---|---|---|---|
| Mini PC, AMD Ryzen 7 8745H, otherwise idle | First 900 frames of eight cartridges | 355 to 623 | 373 to 652 | 649 to 1,260 |
| Mini PC | Frames 1,800 to 3,600 of the same eight (their self-running demos) | 274 to 531 | 282 to 549 | 525 to 1,154 |
| Mini PC, through the libretro core | First 3,000 frames of three discs | | | 797 to 1,042 |
| Raspberry Pi 5 (Cortex-A76) | First 900 frames of the same eight | 262 to 734 | 418 to 746 | 486 to 911 |
| Raspberry Pi 5 | Frames 1,800 to 3,600 of the same eight | 218 to 561 | 242 to 522 | 470 to 676 |
| Raspberry Pi 5, through the libretro core | First 3,000 frames of three discs (CHD) | 137 to 482 | 391 to 519 | 403 to 585 |
| RG353M (RK3566, Cortex-A55 at 1.8 GHz), otherwise idle | First 900 frames of the same eight | 50 to 153 | 78 to 160 | 116 to 222 |
| RG353M | Frames 1,800 to 3,600 of the same eight | 45 to 103 | 47 to 94 | 90 to 144 |
| RG353M, through the libretro core | First 3,000 frames of three discs (CHD) | 27 to 86 | 74 to 91 | 85 to 130 |
| Retroid Pocket Nova (SM8550), on its Cortex-X3 at 2.96 GHz | First 900 frames of the same eight | 407 to 689 | 422 to 693 | 705 to 1,299 |
| Retroid Pocket Nova, Cortex-X3 | Frames 1,800 to 3,600 of the same eight | 311 to 643 | 327 to 636 | 566 to 1,059 |
| Retroid Pocket Nova, on a Cortex-A715 at 2.8 GHz | First 900 frames of the same eight | 278 to 450 | 304 to 461 | 534 to 1,025 |
| Retroid Pocket Nova, Cortex-A715 | Frames 1,800 to 3,600 of the same eight | 218 to 390 | 227 to 417 | 468 to 818 |
| Retroid Pocket Nova, through the libretro core | First 3,000 frames of three discs, Cortex-X3 / A715 | | | 836 to 1,097 / 616 to 777 |

The Raspberry Pi 5 and RG353M figures are from 24 December 2026, after Exact and Balanced went onto the
recompiler. The mini PC's and the Nova's are from before that and from before later speed work
(docs/ROADMAP.md, Speed), so Exact and Balanced should be faster there than shown. The discs' times
include starting the core. On the RG353M Fast is above full speed for all eight cartridges, the slowest
at 90 frames a second over its demo, and for the three discs; Balanced is short of 60 on three of the
eight, over their demos only (47 to 55), and Exact on the same three (45 to 54), on the start of a
fourth (50) and on two of the discs. A frontend's picture and sound cost more on top of these figures.

## Building

```
git submodule update --init
cmake -B build && cmake --build build -j2
```

`src/cpu.c` (the 68000) is the one file that takes a while (about a minute) and about 1.6 GB to compile.
The build makes:

- `build/arq_jag_libretro.so`, the libretro core. Copy `libretro/arq_jag_libretro.info` beside it
  into the frontend's info folder.
- `build/jagrun`, which runs a program with no frontend: `jagrun -f 600 -m fast -s 100 -o frames
  game.j64` writes every hundredth frame as an image and prints a hash of the picture and sound.
  `-t` saves and loads a state every 60 frames, `-l` lists the display's registers and the object
  list, `-r file` writes the RAM out at the end, `-e file` reads the cartridge's EEPROM from the file
  (if there is one) and writes it back at the end, and `-E bits` gives the EEPROM's size (6, 8 or
  10 address bits, or 0 to choose by the program) and prints what it was at the end. `-L in:out`
  joins two jagruns by a link cable through two named pipes, one's out the other's in, and runs them
  in step.
  `-i 3` runs both RISC processors an instruction at a time, and `-I 3` by the interpreter's faster
  loop, as where there is no memory for compiled code.
- `build/riscfuzz`, the check of the recompiler and of the interpreter's faster loop (`ctest` runs
  2,000 rounds of each).
- with `-DARQ_JAG_APP=ON`, the standalone app.

## The libretro core

It opens cartridges (`.j64`, `.jag`, `.rom`, `.bin`, whole or without their first 8 KB), programs
(`.abs`, `.cof`, `.prg` and JagServer files, for RAM or linked to run from the cartridge) and
Jaguar CD discs (`.cue`, `.chd`, and an `.m3u` list of them), and any of these in a `.zip` or `.7z`. A disc
is read from its archive without unpacking it where that can be done; the Archives option has the other
ways. Other kinds of disc image aren't taken, as they don't give the core a Jaguar CD's two sessions
([docs/OPEN-QUESTIONS.md](docs/OPEN-QUESTIONS.md), 38). The system folder may hold:

| File | What it is |
|---|---|
| `jagboot.rom` | The console's boot ROM (128 KB). Optional: without it, or with the Boot ROM option off, the core sets the console up itself and starts the game |
| `jagcd.rom` | The CD unit's ROM. Needed to start a disc |
| `jagwave.rom` | The sound processor's wave table ROM (4 KB). Not needed: the core makes the tables from formulas that give the console's numbers (its two noise tables, noise like them), and a file here is used in their place |

The cartridge's EEPROM is the save file: 128 bytes, or 512 bytes or 2 KB for the few aftermarket
cartridges that have a larger part. The Save Chip option, left on Auto, knows those; for any other
game that turns out to have a larger one, choose its size there to keep the save whole from one
session to the next. A disc's save file holds the CD unit's own save memory and, after it, a save
cartridge in the unit's slot (Atari's Memory Track, 128 KB, the CD Save Cartridge option), where
discs that support it keep their saves; so each disc has a cartridge of its own. A disc's save from
an earlier version, the unit's memory alone, loads as it was. The controller:

| RetroPad | Jaguar |
|---|---|
| D-pad, left stick | D-pad |
| B, A, Y | B, A, C |
| Start, Select | Pause, Option |
| L, X, R | 1, 2, 3 |
| L2, R2 (both) | 4, 6 (5) |
| Right stick left, up, right, down | 7, 8, 9, 0 |
| L3, R3 | `*`, `#` |

A keyboard's number keys press the first controller's keypad too, with `-` for `*` and `=` for `#`.
With the Pro Controller option on, L, X and R press its X, Y and Z (the keypad's 9, 8 and 7), and
L2 and R2 are its shoulder buttons as they are the keypad's 4 and 6 either way. The Left Stick as
D-Pad option, on by default, is what makes the left stick press the D-pad, on every controller; on a
port set to the rotary controller the stick turns that instead.

Cheats are Pro Action Replay codes: an address of 6 or 8 digits, then a byte, word or long to hold
there (`003D00:FFFF`, `00003D00 00FF`), several of them with `+` between. Each is written after every
frame.

Each port takes a controller, a Team Tap or a rotary controller (the Port 1 and Port 2 options), as
Atari's hardware release notes describe them. A Team Tap takes four controllers: the first is the
port's own player (1 or 2), and the other three are players 3 to 5 on the first port and 6 to 8 on
the second. A rotary controller is turned with the mouse or the left stick, and the port's player
uses the controller plugged through it.

The Link Cable option joins two players' consoles through the frontend's netplay, as a JagLink cable
joins two consoles' serial ports: each player runs their own console, and what one sends reaches
the other a little later. Both players set Link Delay the same; the default, 8 ms, is half a
console frame, and a longer one gives a slow connection room at the cost of the games' own
patience. Each console waits for the other's part of every quarter frame, so the slower machine or
connection sets the pace. If one player's console sends nothing for five seconds, the two stop
keeping step until the next connection: each then takes what the other sends as it comes, and the
game decides whether its link held. With it off, netplay
shares one console between the players as usual.

The Resolution option draws the picture at 2x, beside the console's, which goes on as it was: the
game runs the same, and states, replays and the link cable are unaffected. The blitter keeps, for
each pixel it copies from a picture it walks (a textured wall, floor or sprite), where in that
picture the pixel came from; the 2x picture samples each such pixel's other three quarters half way
to its neighbours' places, and draws an object the object processor shrinks with the pixels and
lines the console leaves out. Everything else is the console's picture enlarged. A texture the
graphics processor draws by itself, not through the blitter, gains nothing. Those surfaces are sampled once
the field's picture is done, on four threads beside the emulation: on a four-core Cortex-A55 handheld
that takes two 2x test scenes from 17 to 31 and from 53 to 65 frames a second.

## Sources

The machine is written from Atari's own documents (the Jaguar Technical Reference Manual, revision
8, and the developer notes on its faults), from notes made from the chips' design netlists, and
from what the console's own programs need when run on it: the boot ROM, the CD unit's ROM,
cartridges and discs. Other emulators are not taken as evidence of what the hardware does. Where
the documents and a program disagree, `docs/OPEN-QUESTIONS.md` says which was followed and why. The CRY colour table is the manual's, as MAME carries it (BSD-3-Clause,
Aaron Giles).

## License

GPL-2.0-or-later; see `LICENSE` and `LICENSES/`.
