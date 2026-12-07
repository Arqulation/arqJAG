# Open questions

Arqulation's rule is that the manufacturer's documents come first, then objective tests on the
hardware, that other emulators and FPGA cores are not evidence, and that no disagreement between
sources is settled quietly. This file is where arqJAG's are reported. Each entry says what the
sources say, what the code does now, and where the code is. **Every one of them is waiting for a
decision or for a test on a real console.**

The sources read here: the Jaguar Technical Reference Manual (revision 8), notes made from Atari's
later developer notes and from the chips' design netlists ("the netlist notes" below means those
notes' reading of the netlists, not a reading made here), and what the console's own programs do
when run: the boot ROM, the CD unit's ROM, retail cartridges and discs. A program that only works
one way is taken as evidence of how the hardware behaves, and each entry that leans on one says so.
No test was run on a real console.

## Where a source was not followed

1. **Graphics processor object and YPOS.** The manual has the object act only on the line its YPOS
   names (7FF for every line). A public demo written for the console leaves YPOS at 0 or 1, reaches
   the object through a branch object on one line, and shows nothing unless the interrupt comes on
   that line. The code raises the interrupt on whichever line the object processor comes to the
   object. `GPU_OBJECT_BY_LINE` in `src/tom.c` builds the manual's rule instead.
2. **Stop object.** The manual has a stop object stop the object processor and interrupt the host.
   A retail cartridge ends its list with a stop object whose bit 3 is clear and treats an object
   processor interrupt as a fault; others end theirs with bit 3 set and wait for the interrupt. The
   code interrupts only for a stop object with bit 3 set (`opRun`, `src/tom.c`).
3. **Blitter inner count of zero.** The manual: a count of 0 is 65,536. The netlist notes: the
   outer count of 0 is 65,536 lines, but an inner count of 0 is one step of the loop. The code
   follows the netlist notes (`blit`, `src/blitter.c`).
4. **The order of the blitter's 64-bit data registers.** Nothing read here says outright which
   long of the pattern, source and destination data is at the lower address. The code has the low
   long at the lower address, with the high long the first into memory: Tom's other 64-bit
   register (the object the object processor has latched) is read least significant part first, the
   netlist notes put a single pixel's data in the low long, and a public blitter test cartridge
   passes this way and fails the other (`blitWrite32`).
5. **Stopping a RISC processor from outside.** The manual: only the processor itself can clear
   its GO bit, though any processor can set it. The code lets a write from the 68000 clear it
   (`RISC_CTRL` in `src/risc.inc`). Nothing run here has been seen to depend on either.
6. **The serial port's edges.** The manual's text has the right word received go to its register
   after the falling edge of the word strobe and the left after the rising edge; its timing diagram
   has the left word sent while the strobe is high, which ends at the falling edge. The CD unit's
   program takes its interrupt on the falling edge and builds each long of a disc's data from
   F1A14C (high half) and F1A148 (low half); the data only comes out whole if F1A148, the left
   register, is the one just filled. The code follows the diagram: a left word, then the strobe
   falls; a right word, then it rises (`jerrySerialIn`, `src/jerry.c`).

## Where a choice was made with no source to settle it

7. **How long a blit takes.** Two clock ticks for the write of each step of the inner loop and two
   for each read (source, destination, the two Z reads, the Z write), four between lines; a step is
   a pixel, or a phrase in phrase mode. Two ticks is the netlist notes' length of a memory cycle on
   an open page of the RAM; page misses, the loop's own states and the bus being taken by the
   object processor are not counted. The blit's work is done whole when it is started, and nothing
   sees it half done; for its time the blitter reads as busy, the 68000 (below it on the bus) is
   stopped, and the graphics processor (above it, by the manual's order of bus priority) goes on
   running, with the blitter's interrupt at the end. A disc's program starts a blit from its
   interrupt routine and has to be back in time for the CD unit's next interrupt; with the graphics
   processor held for the blit it lost data. The public wireframe demo's own time bar, which clears
   its screen with one long blit, stays off the picture at this rate and came onto it at three ticks.
8. **The blitter's pointers.** When an address is made X is 16 unsigned bits and Y 12 unsigned
   bits, the higher ones ignored, as the manual has them (a clear done as one line of 64,000
   pixels needs X past 32,767). With clipping on, a pixel is outside for X or Y below zero as
   signed numbers or at or past the clip size. A line whose Y puts it past the 2 MB of RAM is
   written nowhere: writes from 200000 to 7FFFFF are dropped, while reads there see the 2 MB
   again. The manual's map has a first bank of RAM up to 3FFFFF and room for a second, which the
   console doesn't have, from 400000; what the real machine gives for either is not known here.
   A cartridge draws spans hundreds of lines above its window (Y negative as a signed number),
   which only do no harm if they land there.
9. **Phrase mode** is done a pixel at a time and comes to the same memory for whole phrases. The
   masks at a blit's two ends are what its pixels come to, the pointer is left at the next phrase,
   and shading and Z step once a phrase with lane 3 the leftmost pixel. Not modelled: the faults
   the manual lists for the blitter beyond the two the code has (pointer registers read at the
   wrong addresses; A2's Y-add tied to A1's), a blit stopped by the collision logic, BUSHI.
10. **ADDDSEL** adds the source to the destination as signed offsets, the intensity and each of a
    16-bit pixel's two colour fields stopping at their ends; **BCOMPEN** uses the lowest bit of a
    source pixel wider than one bit. Neither was checked against anything.
11. **RISC instruction times.** One tick for most instructions, two for one that writes a register
    from the ALU, three for MOVEI and a load from the chip's own RAM, two for a store, more for the
    indexed forms, jumps taken, DIV (18), loads and stores outside the chip (9 and 6) and an
    interrupt (6). These are the netlist notes' figures; none was measured here. The high long
    register being overwritten by any outside load (one of Tom's listed faults) is not modelled.
12. **MMULT** takes its row from register bank 1 whichever bank is in use, reads its coefficients
    from the low 4K of the chip's RAM, and takes two operands from each register low half first.
    The order of the halves is a guess.
13. **Single stepping** a RISC processor: a write that asks for a step lets one more instruction
    run after the one that wrote it, and the step is used up by that instruction only.
14. **A RISC processor's RAM from outside.** The manual: it is seen 16 bits wide and has to be read
    and written as longs, low address then high, always in pairs. The code keeps the first word of
    a pair and writes the long when the second comes, and on a read of a first word keeps the long
    for the second (`RamBusRead16`, `RamBusWrite16`, `src/risc.inc`); a retail cartridge that
    changes a pointer its graphics processor is using needs the write to land whole. What a lone
    half does (a second word with no first, or a first never followed) is a guess: a lone second
    word is written over the long as it stands.
15. **A RISC interrupt's return address.** The manual: the address of the last instruction executed
    is pushed, and the handler adds two. The code pushes the address of the next instruction less
    two, which is the same after an ordinary instruction; after a jump it is two below the jump's
    target (`TakeInterrupt`). MOVEI, MMULT, the multiply-and-accumulate run and a jump with the
    instruction after it are not interrupted, as the manual says.
16. **Interrupts waiting.** Tom's and Jerry's interrupt latches are set only while the source is
    enabled (a retail cartridge's handler goes round for ever otherwise). A RISC processor's own
    latches are set only while it is running: nothing read here says what a stopped one does with
    an interrupt, and the programs settle it. Cartridges force interrupt 0 on a stopped processor
    and then start it with that interrupt enabled, and must not get it; and a sound program several
    cartridges share enables the serial interrupt in its first instructions, before its handler's
    registers are set up, after the serial port has been interrupting all through its loading, and
    with one of those kept it never comes back from its first interrupt. Keeping them was tried
    for the CD unit (a disc's loader stops the graphics processor while the drive goes on
    interrupting) and no disc needed it. A write of 1 to a RISC processor's interrupt mask does
    nothing, as the manual says (programs write it).
17. **Scaled objects.** The vertical remainder is read as eight bits at 16 to 23, three of them
    whole. Each line of the display takes one from it, and while it is below zero VSCALE is added
    and a line of the object is used up. The horizontal scale starts each line with a remainder of
    one whole pixel.
18. **The display's lines.** A line is one of the display's from VDB up to VDE (a VDE past the last
    line, as Atari told programs to set it, means to the end of the field). Lines start on even
    counts of VC only, so an interlaced display is shown as its fields one after another. The
    picture is what lies between HBE and HBB and between VBE and VBB. A program may change the
    pixel width part way down the picture: the picture is made as wide as the narrowest pixel the
    field before used, and each line fills it at its own width (`showLine`).
19. **The object processor's time.** It takes the bus from the 68000 for as long as its list takes
    on each line, and for no more than the line: a list with no end is cut off there and begun
    again on the next line.
20. **Jerry's timers** stop for a period under 16 ticks, and Tom's programmable timer never runs
    faster than that. This keeps a wrongly set timer from taking all of the time; the real limit is
    not known here.
21. **The DACs.** F1A148 is taken as the right channel and F1A14C as the left (Atari's own equates
    for the DACs, as remembered; the manual's register list names them the other way), written
    values are heard at once (not at the next word clock), and sound is silent until the mute bit
    (JOYSTICK bit 8) is set. For data received the code has F1A148 as the left word (entry 6), so
    one of the two is likely wrong about which ear a CD's sound comes out of.
22. **The EEPROM** (a 93C46, 64 words) is clocked by any access to F14800-F14FFF and selected by
    any to F15000-F15FFF. Its data out is bit 0 of the joystick register. Its data in is D0 of a
    write to F14800-F14FFF: a retail cartridge's routine writes each bit of a read command there
    (8001, 0003, 0006, ... : the start bit, the opcode 10 and the address, each the value shifted
    on by one) and then reads F14800 and the joystick register in turn for the word. A read of
    F14800 clocks the EEPROM with the last bit written. (Data in was first taken from bit 0 of the
    joystick register, which no cartridge's command ever reached: none was read.) Larger parts
    (93C66, 93C86) are in the code but nothing chooses them. `src/jerry.c` (`eeClock`).
23. **The second controller's** row select is taken as bits 7 to 4 in the reverse order of the
    first's.
24. **Starting without the boot ROM.** The machine is left as the boot ROM, run here, leaves it
    when it starts a cartridge: supervisor mode with the stack at 4000, VMODE 06C1, MEMCON1 1861
    with the cartridge's width bits, MEMCON2 35CC, and the video registers it sets for NTSC or
    PAL. Guesses: the object processor is off until the program gives it a list (the boot ROM
    leaves its own list showing), RAM is zero, and a program loaded into RAM gets the stack at
    200000 (`jagPower`, `src/jag.c`).
25. **A cartridge image without its first 2000 bytes** (some are kept that way: the boot ROM's
    check data and the header are missing, and the file is that much short of a power of two) is
    loaded with its code at 802000 behind a header made for it (`jagLoad`, `src/jag.c`).
26. **The wave table ROM.** With no dump, the eight tables are made from formulas (sines and their
    sums, a triangle, noise). A program that plays them will sound close but not the same.
27. **The 68000.** Every interrupt is level 2 through vector 64 (the manual). The acknowledge is
    taken as an ordinary bus cycle of four clocks, Tom answering with the vector. TAS writes its
    result back: cartridges keep their busy flags with it.
28. **How long the 68000's bus cycles are.** The manual has one timing diagram, a ROM read by the
    68000: Tom takes a tick to see the address strobe, a tick to decode, gives the memory its
    cycles and then sends the acknowledge. With the 68000's own rules (the strobe a clock into its
    cycle, the acknowledge looked for once a clock, a clock and a half after it is seen) the code
    makes a ROM cycle 18 ticks at the speed MEMCON1 is reset to (16, 14 and 14 at the faster ones,
    10 at the test speed), a RAM cycle 10, and a cycle to Jerry 14 at the usual IOSPEED (26, 18
    and 12 at the others), against the 68000's bare 8 (`src/cpu.c`). The boot ROM leaves MEMCON1
    at 1865 for the cartridges tried, which is the ten-tick ROM. Not known: where in a tick
    the strobe falls and how late the acknowledge is (a tick more makes ROM 20 and RAM 12); RAM
    cycles that change the row address, three to seven ticks more by the manual and not counted;
    Tom's own registers and the graphics processor's RAM, taken as 8. What the programs say: four
    cartridge images share a sound program that enables the serial interrupt before the registers
    its handler works with are loaded, so its first interrupt has to miss about 260 ticks in every
    1280, and where it falls is set by the 68000's time since the port was set going. With ROM
    cycles of 8 ticks two of the four die there; with 10, 12 or 14 one does; with 20 one does,
    whatever RAM and Jerry were given; with 18 none does, with RAM at 8 or 10 and Jerry at 8 or
    14. That settles 18 for ROM as far as four programs can and says nothing about the others.
    A 68000 program run from the cartridge is less than half as fast as the bare figure made it:
    two demo cartridges that showed their title within 25 seconds now take about 75.
29. **A cartridge smaller than its address space.** The manual gives the cartridge 800000 to
    DFFFFF and says nothing of what a smaller one shows above its end. The code has an image of
    one, two or four megabytes seen again up to DFFFFF, as ROMs that are not wired to the higher
    address lines would be; one of any other size reads FFFF past its end (`jagRead16`,
    `src/jag.c`). What a program says: a two-megabyte cartridge compares a long 200000 above
    where it sits with its own, and stops at once when it reads FFFF there. Nothing was
    measured on a console.
30. **A RISC processor's long load or store outside its own space.** The manual says the address
    of a LOAD or STORE "must be long-word aligned" and not what happens when it isn't. The code
    leaves out its low two bits, as a word's low bit is left out (`LoadOut` and `StoreOut`,
    `src/risc.inc`). What a program says: one cartridge's graphics processor loads a long from an
    address two past a long boundary when it places its title screen. With the bits left out it
    reads the first line of the display and the title sits on the screen; with them kept it reads
    the last, puts the title below the display, and shows nothing more than its logo. A phrase load
    or store is two such longs; whether one at an address that is not a phrase boundary takes the
    phrase around it is not known. Nothing was measured on a console.
31. **MTOI.** The manual: "Extract the mantissa and sign from the IEEE 32-bit floating-point number
    in the source register, and create a signed integer in the destination. The most significant bit
    is bit 23, but it is sign extended." It can be read two ways: bit 23 as the sign, copied into
    bits 24 to 31 above the 23 bits of the mantissa as they stand; or bit 23 as the mantissa's own
    top bit, the one an IEEE number leaves unstored, with the whole negated when the sign is set.
    The code takes the second (`src/risc.inc`). What a program says: one homebrew cartridge's
    graphics processor adds two floating-point numbers by MTOI on both, a shift of one by the
    difference of their exponents, an add, ABS and NORMI on the sum, and puts the exponent, the sign
    of the sum and its 23 low bits back together. Read the first way, 1.0 and 1.0 add up to 0 and
    -1.5 and -1.5 to -1.0, and the cartridge works out the spans of its triangles to be 32,767
    pixels long and all but stops after its third screen; read the second way the sums are right and
    it plays. NORMI, which gives the shift that brings a value's top bit to bit 23, fits the second.
    In 4,000 frames of each of the 93 cartridges no other program ran MTOI in code of its own.
    Nothing was measured on a console.
32. **A RISC processor's RAM written a word at a time from outside.** The manual: the RAM "must
    always be accessed as long words in the order low address then high address", and not what
    happens otherwise. The code holds a word written at a long's low address in one latch, whatever
    long it belongs to, and a word written at a high address puts the long into the RAM with the
    latched word above it (`RamBusWrite16`, `src/risc.inc`). What a program says: one cartridge's
    68000 copies a block of longs into a voice table in the sound processor's RAM backwards, with
    MOVE.L -(A0),-(A1), and the 68000 writes each such long high address first. The sound processor
    walks the table all the while and jumps through each entry's first long. With the word at the
    high address put into the RAM below the upper half already there, it once read half an old entry
    and half a new one, ran off into the RAM outside and never made a sound again, a minute after
    the cartridge starts with no one at the controls; with the latch, each long takes the upper half
    of the one written before it, which in that block is always 0, and the entry is right at every
    moment. In 4,000 frames of each of the 93 cartridges, no other program wrote a word that the two
    ways put in differently. A word written only at a high address, or a byte written, is a guess
    either way. Nothing was measured on a console.

## The CD unit

What follows was worked out by running the CD unit's own ROM and discs, with Atari's developer
header for the unit as remembered (it was not on the machine). The unit's ROM reads a disc's table
of contents, checks a signature over it, and starts the disc's program only if all of it is right,
so much of this is held to by that check; the rest is marked.

33. **The cartridge space.** The unit's ROM copies itself to RAM and then expects the cartridge
    space to show the cartridge in the unit's own slot. The code shows the ROM until the first
    write to BUTCH and the empty slot (FFFF) from then on (`jagRead16`, `src/jag.c`). What really
    makes the change is not known; a cartridge in the unit's slot is not emulated.
34. **BUTCH's interrupt bits.** Bit 0 lets interrupts through; bits 1 to 6 enable the FIFO half
    full, a subcode frame, a subcode time match, room for a command, an answer waiting and a data
    error; bits 9 to 14 say which is waiting. This is the developer header's layout and the ROM
    uses it so. The interrupt goes to Jerry's external input. Guesses: an interrupt is also raised
    when a write enables one that is already waiting; reading BUTCH clears nothing.
35. **The drive's commands and answers** are those the ROM and discs sent: 01 play a track, 02
    stop, 03 a session's first and last track and lead-out, 04 pause, 05 go on, 10 to 12 go to a
    minute, second and frame, 14 a session's tracks, 15 the mode, 18 spin up, 51 the volume, 54 the
    number of sessions, 70 the converter's mode. A session that isn't there answers 0400. The mode's
    low two bits are 1 for single speed and 2 for double, and bit 3 is CD-ROM data (the ROM's own
    mode routine makes it so). Guesses: every answer comes at once, with no seek time; the disc is
    under the head as soon as it is asked for; the answers to 04, 05, 18, 51 and 70 are from memory.
36. **A disc's data as words.** The disc holds data with each pair of bytes swapped, so a long of
    data is two 16-bit samples; the first is a right-channel word and the second the left-channel
    word of the next sample. Every one of the 28 discs looked at has its header at an offset of 2
    in a sample of 4 bytes, the ROM's header reader builds its longs that way (entry 6), and the
    signature check passes only with the data read so. The code sends a sample as its left word
    and, half a sample later, its right (`cdEvent`, `src/cd.c`).
37. **The FIFO** holds longs, each the right word of one sample and the left of the next; it is
    sixteen deep and half full at eight, and a read at either DFFF24 or DFFF28 takes the oldest
    long (the ROM's read routine takes eight an interrupt, from the two addresses in turn, and
    needs each to be a whole long of data). Guesses: full, it loses its oldest long; empty, it
    reads as zero; bit 4 of I2CNTRL (something in the FIFO) is only read.
38. **Sessions and the table of contents.** An image holds the two sessions' tracks one after
    another; on the disc the second session's start 11,400 sectors later (the first's lead-out of
    6,750, the second's lead-in of 4,500 and the pregap of 150). The code moves them there
    (`readToc`, `libretro/libretro.c`): the unit's ROM hashes the table of contents and compares it
    with a value signed in the disc's header, and with the tracks so placed the hash is the signed
    one. Which track begins the second session comes from a cue sheet's `REM SESSION` lines, or
    failing those from the first track whose header is the one the unit's ROM looks for: "ATRI"
    sixteen times, then "ATARI APPROVED DATA HEADER ATRI " ending in a space (the ROM holds those
    32 bytes). Other tracks, the first session's among them on some discs, have the same with "!"
    in place of the space. On all 28 discs looked at, the first track with the ROM's text is the one
    the sheet starts the second session with. Arqulators' disc reader does not give sessions
    itself, and a CHD made by chdman 0.285 does not record them, so a CHD always takes the header
    route. MAME has since added a session record to CHDs, which the disc reader does not yet read.
39. **Not done.** The subcode (its interrupts and data registers), data errors, the unit's own
    save memory (a serial EEPROM at BUTCH + 2C, which reads as nothing), a cartridge in the unit's
    slot, and seek and spin-up times.

## Cartridge images and what is on the cartridge

40. **A cartridge image without its first 2000 bytes.** Some sets hold each cartridge twice, once
    whole and once from 802000 on, without the boot ROM's check data and the header. The code
    takes a file with no header of its own whose size is 2000 short of a power of two, or (from a
    megabyte up) of a whole number of 20000-byte blocks, for one of these: it puts the file at
    802000, makes a header saying 32-bit ROM and a start at 802000, and starts it without the boot
    ROM, which would turn away the missing check data (`jagLoad`, `src/jag.c`). What the programs
    say: of 186 such files in one aftermarket set, each the same bytes as the whole image from
    2000 on, 177 give the same picture and sound as their whole images over 1,500 frames, four
    more run with their timing a little apart, and two run where their whole images don't (43).
    Two whole images start somewhere other than 802000, and a file without the header can't say
    so; one of them shows nothing. One file is of a size no cartridge is and isn't taken for one.
    Guesses: the start, and the ROM width the header gives.
41. **A program linked to run from the cartridge.** An Atari linker absolute file or a COFF file
    whose text is at 802000 or above is put into a cartridge made for it, behind a header with its
    run address, and started without the boot ROM. A JagServer file whose length is 0 has its
    code run to the end of the file. Both are what the files themselves hold (their text and data
    sizes, their addresses, the bytes after the header); the six aftermarket programs in these
    forms show their title screens.
42. **Hardware a cartridge looks for at F16014.** 34 ports in one aftermarket set unpack themselves
    into RAM and then test the cartridge. First they write 4004 and 1500 to C00000, write a long to
    800000 and read C00000; if the long is there, they skip the next test. If not, they read the
    long at 802000, write 12345 to F16014 (in Jerry's space) and read 802000 again: if it reads as
    before, they go back to their start and unpack again, so they never get past it; if it has
    changed, they write 543210 to F16014 and go on. So something on the cartridge, or on the flash
    cartridge they were made for, changes what the cartridge reads after that write. Nothing found
    says what that hardware is or what it shows, so it is not made, and these 34 stay in their loop.
43. **A program that looks for a Skunkboard.** One demo writes the Skunkboard's commands to
    C00000 and reads that address back, taking FF in its high byte as the answer it wants. On a
    one-megabyte cartridge, C00000 is the cartridge's first word again (entry 29). The whole image
    has the boot ROM's check data there and the demo shows nothing; the image without its first
    2000 bytes has FFFF there and the demo runs. What a flash cartridge without a Skunkboard
    answers at C00000 is not known.
