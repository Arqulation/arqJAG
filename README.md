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
| Graphics processor (Tom) and sound processor (Jerry) | One RISC core, `src/risc.inc`, built twice (`gpu.c`, `dsp.c`) with each chip's memory and its own few instructions. An interpreter that counts each instruction's clock ticks, and a recompiler (`src/riscjit.inc`) written with Arqulators' `emit/`, so it runs on 64-bit ARM and x86-64 |
| Object processor | Bitmap and scaled bitmap objects at 1 to 24 bits a pixel, branch, stop and graphics processor objects, drawn a line at a time into the two line buffers |
| Blitter | One loop that every pixel can go through: both address generators, the logic function, pattern and source data, bit and data comparators, Z buffer, Gouraud shading, clipping. A fill with the pattern or a copy with nothing to test, along a row of the RAM, has a loop of its own that writes the same pixels |
| Video | Tom's timing registers set the picture's size and rate; CRY, RGB16, mixed and 24-bit modes |
| Jerry | Both timers, the serial sound port to two 16-bit DACs, the controllers, the cartridge's EEPROM |
| CD unit | Butch's registers, the drive's commands, the table of contents with its sessions, data and sound through the FIFO and the serial port. The unit's own ROM reads a disc, checks its signature and starts it. Not there yet: the subcode, the unit's save memory, seek times |

Three modes, as in the other Arqulation emulators. **Exact** steps the 68000 and both RISC
processors a clock tick at a time. **Balanced** lets each run 64 ticks before the others catch up.
**Fast** runs the RISC processors' recompiled code, 512 ticks at a time. All three are
deterministic, and a state saved in one loads in the others.

## Status

Everything below was run with no one at the controls: a program is started and left alone, and
what is on the screen afterwards is looked at. Nothing has been played by hand, sound has not been
listened to. The ARM machines used are a Raspberry Pi 5 and two handhelds, an Anbernic RG353M and a
Retroid Pocket Nova; an AMD mini PC is the second x86-64 machine.

| Check | Result |
|---|---|
| 93 cartridge images (the released library with its betas, prototypes and demos), 25 seconds each, started without the boot ROM | 83 show a picture at the end, the same 83 in Balanced and in Fast. Of the other 10: 3 show a screen of their own text and wait there for a button, and go on when one is pressed (into play, to a title and a race, to the next screen); 4 show pictures before and after it (the end falls on a fade); 2 take about 70 seconds to show their first; and 1 is a development image whose own start code calls routines the image holds only as FFFF bytes (the boot ROM turns it away with its red screen) |
| The same 93 for 4,000 frames (about 67 seconds), in Balanced and in Fast, looking only at where each processor is at the end | Each in code of its own but for the development image's, and in Fast one cartridge's graphics processor: a minute in, it jumps into code of its own that it has not loaded yet, and stops. Balanced runs that cartridge on through its demo |
| The boot ROM | Runs to its end and starts a cartridge |
| The CD unit with its own ROM, 28 disc images (cue and bin), 50 seconds each, through the libretro core | The ROM reads, checks and starts every one; all 28 show their own logos, videos or title screens |
| The same 28 discs as CHD images (made with chdman 0.285), 50 seconds each, through the libretro core | The same pictures as from their cue sheets, all 28. Such a CHD doesn't say where the second session begins; the core takes the track whose header is the one the CD unit's ROM looks for |
| An aftermarket set on the Retroid Pocket Nova: 434 images (192 cartridge images, 186 of the same again without their first 8 KB, and 29 `.abs`, 21 `.cof` and 6 JagServer programs), 25 seconds each, started without the boot ROM | 331 show a picture at the end, the same 331 in Balanced and in Fast. Of the other 103: 68 are 34 ports, in both forms, that test for hardware on their cartridge and start over without it (`docs/OPEN-QUESTIONS.md`, 42); 2 are a demo looking for a Skunkboard (43); 2 are images without their first 8 KB that can't say how they start (40); and 31 are 14 programs not yet looked into, most showing a few colours at the end |
| `riscfuzz`: the recompiler against the interpreter, on random programs with random interrupts, comparing the whole machine after each stretch | 4,000 rounds (6.8 million clock ticks) with no difference on x86-64 after the last change to the code; 40,000 rounds earlier |
| The 64-bit ARM build, on a Raspberry Pi 5 and an RG353M handheld | `riscfuzz`: 2,000 rounds (3.4 million clock ticks) with no difference, and 6,000 more under qemu. Eight cartridges over 900 frames in all three modes, and 18 more over 600 frames in Balanced and Fast under qemu: every run the same picture and sound as the x86-64 build, on both machines. The libretro core with the CD unit's ROM, three discs over 3,000 frames: the same pictures as on x86-64, on both. `riscfuzz` on the handheld: 2,000 rounds with no difference |
| The 64-bit ARM build on a Retroid Pocket Nova | All 93 cartridges over 1,500 frames in Balanced and Fast: every run the same picture and sound as x86-64. Three discs through the libretro core over 3,000 frames: the same pictures. `riscfuzz`: 2,000 rounds with no difference |
| The cartridge's EEPROM (the save) | 56 of the 93 read it in their first 25 seconds and 39 write it (a blank one is a first start). Started again with what they wrote, each reads it back, and none changes it |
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
| Raspberry Pi 5 (Cortex-A76) | First 900 frames of the same eight | 222 to 358 | 239 to 369 | 394 to 793 |
| Raspberry Pi 5 | Frames 1,800 to 3,600 of the same eight | 181 to 333 | 187 to 340 | 380 to 634 |
| Raspberry Pi 5, through the libretro core | First 3,000 frames of three discs | | | 498 to 623 |
| RG353M (RK3566, Cortex-A55 at 1.8 GHz), otherwise idle | First 900 frames of the same eight | 56 to 90 | 59 to 92 | 89 to 188 |
| RG353M | Frames 1,800 to 3,600 of the same eight | 45 to 83 | 46 to 82 | 80 to 158 |
| RG353M, through the libretro core | First 3,000 frames of three discs | | | 104 to 146 |
| Retroid Pocket Nova (SM8550), on its Cortex-X3 at 2.96 GHz | First 900 frames of the same eight | 407 to 689 | 422 to 693 | 765 to 1,359 |
| Retroid Pocket Nova, Cortex-X3 | Frames 1,800 to 3,600 of the same eight | 311 to 643 | 327 to 636 | 596 to 1,084 |
| Retroid Pocket Nova, on a Cortex-A715 at 2.8 GHz | First 900 frames of the same eight | 278 to 450 | 304 to 461 | 534 to 1,025 |
| Retroid Pocket Nova, Cortex-A715 | Frames 1,800 to 3,600 of the same eight | 218 to 390 | 227 to 417 | 468 to 818 |
| Retroid Pocket Nova, through the libretro core | First 3,000 frames of three discs, Cortex-X3 / A715 | | | 836 to 1,097 / 616 to 777 |

On the RG353M Fast is above full speed for all eight cartridges, the slowest at 80 frames a second
over its demo; Exact and Balanced are short of 60 on three of the eight there. On the Nova's A715
cores every mode is above 200 frames a second for all eight. A frontend's picture and sound cost
more on top of these figures.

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
  (if there is one) and writes it back at the end.
- `build/riscfuzz`, the recompiler's check (`ctest` runs 2,000 rounds of it).
- with `-DARQ_JAG_APP=ON`, the standalone app.

## The libretro core

It opens cartridges (`.j64`, `.jag`, `.rom`, `.bin`, whole or without their first 8 KB), programs
(`.abs`, `.cof`, `.prg` and JagServer files, for RAM or linked to run from the cartridge) and
Jaguar CD discs (`.cue`, `.chd`). The system folder may hold:

| File | What it is |
|---|---|
| `jagboot.rom` | The console's boot ROM (128 KB). Optional: without it, or with the Boot ROM option off, the core sets the console up itself and starts the game |
| `jagcd.rom` | The CD unit's ROM. Needed to start a disc |
| `jagwave.rom` | The sound processor's wave table ROM (4 KB), if you have read one out. Without it the tables are made from their formulas |

The cartridge's EEPROM is the save file. The controller:

| RetroPad | Jaguar |
|---|---|
| D-pad | D-pad |
| B, A, Y | B, A, C |
| Start, Select | Pause, Option |
| L, X, R | 1, 2, 3 |
| L2, R2 (both) | 4, 6 (5) |
| Right stick left, up, right, down | 7, 8, 9, 0 |
| L3, R3 | `*`, `#` |

A keyboard's number keys press the first controller's keypad too, with `-` for `*` and `=` for `#`.

## Sources

The machine is written from Atari's own documents (the Jaguar Technical Reference Manual, revision
8, and the developer notes on its faults), from notes made from the chips' design netlists, and
from what the console's own programs need when run on it: the boot ROM, the CD unit's ROM,
cartridges and discs. Other emulators are not taken as evidence of what the hardware does. Where
the documents and a program disagree, `docs/OPEN-QUESTIONS.md` says which was followed and why. The CRY colour table is the manual's, as MAME carries it (BSD-3-Clause,
Aaron Giles).

## License

GPL-2.0-or-later; see `LICENSE` and `LICENSES/`.
