# Roadmap

What is left, most pressing first. `docs/OPEN-QUESTIONS.md` has the questions of fact; this is the
work.

## Compatibility

- **The cartridges that don't run.** The retail library has been run with no one at the controls
  (the README has the count). Those that show nothing, or the wrong thing, each need the work the
  others took: finding the instruction, the interrupt or the line of the display the program
  depends on. A few show their own fault screen, which is a program telling us what it saw.
  What is left of the 93: the cartridges that are slow to show anything, whose 68000 runs from ROM
  at the speed open question 28 gives. The three betas and demos that stay on a text screen are
  waiting for a button, and the development image's start code calls routines the image doesn't
  hold.
- **Play them.** A picture after 25 seconds of no input says a program starts, not that it can be
  played through. Nothing has been played by hand, and sound has only been checked as "the same in
  every mode", not listened to.
- **The CD unit.** Its ROM reads a disc, checks it and starts it, and discs load and play their
  own video, from cue sheets and from CHD images alike, and its save memory keeps what the ROM puts
  there. An .m3u list of discs can be swapped with the lid open, the lid's behaviour a guess. Left:
  the subcode, data errors, seek times, a cartridge in the unit's slot; no disc in the set uses the
  subcode or needs a second disc, and nothing here describes either (open question 39). Sessions come from a
  cue sheet's REM SESSION lines, a CHD's session entries, or the header the unit's ROM looks for;
  Arqulators' disc reader could give them to every core (`docs/OPEN-QUESTIONS.md`, entries 33 to
  39).
- **The boot ROM** runs to its end and starts a cartridge. Its check of the cartridge has only
  been run on images that pass it.
- **Hardware tests.** The other open-source Jaguar emulator's 152 small test cartridges (memory,
  timing, interrupts, blitter, both RISC processors, object processor, bus), assembled here with
  rmac after small changes to their header and macros, run without a boot ROM (`jagrun -M 100000:4`
  reads each one's result). 137 pass: 134 in 600 frames, 2 more given 4,000 (the 68000's cartridge
  reads take their real time here) and the unaligned access with the Address Errors option. They
  encode that emulator's expectations, and the other 15 expect what the console doesn't do:
  - 3 read what that emulator's own boot code leaves in RAM. Atari's boot ROM leaves vectors 4 and
    100 and address 804 empty when it starts a cartridge, as a start without it does here.
  - 2 want 68020 instructions, which the console's 68000 doesn't have.
  - 3 have interrupt handlers that never clear Tom's latch. The latch holds the 68000's interrupt
    until INT1 clears it (the netlist's MISC.NET), so the handler is entered again for ever.
  - 2 want an interrupt remembered that was disabled when it came. Both latches take the request
    ANDed with its enable, and Tom's from Jerry only at the rising edge of Jerry's line.
  - 1 wants the blitter's bit mask from the first byte of a source phrase; the comparator has the
    last byte of the aligned source (open question 10).
  - 1 has the 68000 stop the sound processor before it runs past 4,096 instructions, with a loop
    that takes 4,200 ticks at the ROM speed the test's header selects (18 ticks a word, which a
    console's own timing bears out, open question 28).
  - 2 want an 8 KB blit to slow the 68000 by 50 half lines, about 3 ms, not a measured figure; here
    it is 14, and this blitter's copy speed is within 10% of a filmed console's.
  - 1 is written to fail always, as a reminder that emulator has no memory refresh.
- **Cartridges with more than a ROM.** The EEPROM comes in its three sizes (open question 22),
  and a GameDrive's page register moves the cartridge's 1 MB pages (42). The rest of the GameDrive
  (its memory card, its files, writing to its memory) and the other hardware some aftermarket
  cartridges carry are not made.
- **Aftermarket cartridges.** The README has the count. The 34 ports that tested for a GameDrive's
  page register and started over without it now start (open question 42). One demo
  looks for a Skunkboard and needs to know what a flash cartridge answers at C00000 (43). Of the
  images without their first 8 KB, one starts somewhere other than 802000, which nothing in the
  file says, and one is of a size no cartridge is (40). The 14 programs left over have not been
  looked into.
- **Two consoles linked.** The serial port and the link cable are made, through `jagrun -L` and
  the libretro core's Link Cable over netplay; the two two-player games here that use it play over
  it. Left: a link over a real network, played by people; the CatBox and its network.
- **Controllers.** The standard controller, the Pro Controller's buttons, the Team Tap and the
  rotary controller are made. The Team Tap was played through on a cartridge here that uses it;
  no program here was seen reading a rotary controller. The bank-switching controllers in
  Atari's notes (analogue joystick, driving controller, 6D controller, head tracker) and the light
  gun are not made: nothing in the sets uses them.

## Accuracy

- **The bus.** One master at a time owns it and the 68000 is stopped for a blit's (unless an
  interrupt has raised it, open question 53) or the object processor's time. The RISC processors
  take it from the 68000 for each access outside their own RAM, and hold each other off, the DSP
  first; they and the blitter wait for the object processor and open RAM rows; the 68000's row
  changes and the RAM's refresh are counted (open questions 7, 11, 19, 28 and 55). Two probe
  programs timed on a console, one run here by `tools/hwtime.c` and one as it is, are met by most of
  these figures (open question 56). Not counted: BUSHI blits holding the RISC processors off, and
  why the DSP's reads cost more beside a 68000 running in the cartridge (charged as the probes have
  it, not understood). ROM read by the RISC processors, the blitter or the object processor is
  charged as RAM.
- **The pace of a program the RISC processors drive.** One figure from a console is known, second
  hand (another emulator's authors filmed it): a cartridge's self-running demo shows a new picture
  every 4.0 fields. Here the same demo shows one every 3.79 fields in Balanced and Exact and 3.57 in
  Fast (3.58 before the bus handed between the RISC processors cost 8 ticks, 2.5 before the
  RAM's rows and the object processor's share of the bus were counted, 3.0 before the RISC
  pipeline's waits, the RISC processors' taking of the bus, the 68000's writes and rows and the
  refresh were, 3.7 before the DSP's reads beside a 68000 in RAM were made as cheap as a console's
  probe has them, 3.55 before the two held each other off), so the core runs that program about 1.06
  times too fast (1.12 in Fast). What is left is not known: the hand-over's 8 ticks are the 68000's,
  not measured, and no cost tried reaches 4.0 (open question 11).
- **The object processor's time** is charged as four ticks a phrase of a bitmap, as two probe
  programs timed on a console have it for 8-bit pixels (open question 19); other depths, and three
  full-width bitmaps on a line, which stop a console's 68000, are not known. Its real time on a line
  decides what a program can change before the beam gets there.
- **The blitter's listed faults** and its collision stop (open question 9).
- **Interlace** as two fields woven, and VMODE changes in the middle of a line.
- **A racing disc's intro movie in Fast.** It ended after about 9 of its 21 seconds, and the
  attract race after it was skipped, when the graphics processor ran as compiled code; interpreted,
  and in Balanced and Exact, it played whole. The 68000's movie player ended it, reading the same
  sectors from the CD unit either way, so it was something the compiled code did differently, not
  lost data. It showed once the bus stopped making the RISC processors wait out a blit that the
  68000 was only waiting for. Since the bus handed between the RISC processors costs 8 ticks (open
  question 11) it plays whole in Fast too, reaching its title 60 fields after the interpreted run
  and going back to it 240 later. What the compiled code did differently was never found, so the
  timing may only have moved away from the edge.

## Speed

- **Full speed on the RK3566 handhelds.** On an RG353M (Cortex-A55 at 1.8 GHz) Fast runs the eight
  cartridges timed at 90 to 144 frames a second over their demos, and Exact and Balanced are short
  of 60 on three of them, at 45 to 55 (README). Done so far, each leaving every picture and sound as
  it was: the object processor draws an unscaled bitmap phrase by phrase, reads a phrase with one load, skips a
  phrase of zeros that would draw nothing (transparent, or added with a colour of 0) and has a loop
  of its own for 16-bit pixels; a line is put out by one loop for each colour mode, a CRY pixel
  converted with one multiply and not again when it is the same as the one before; the blitter
  reaches the main RAM directly, and its fills and plain copies go along a row in a loop of their
  own; and in Fast a RISC processor's wait (a few compiled blocks that store nothing, read only RAM
  and come round with every register as it was) is passed over by whole rounds. On the handheld
  these took the slowest cartridge's demo from 52 to 83 frames a second, and the slowest of the
  eight to 80. A profile of the slowest in Fast then: the object processor and the line
  output 19%, the RISC processors' run loops, wait search and interpreted instructions 18% (the
  wait search's state copies and compares 5% of it), the blitter 13% (most of it the
  pixel-at-a-time loop for Z-buffered, shaded spans), the 68000 with its reads of the bus 13%.
  Since then, still leaving every picture and sound as it was: a wait is watched for only when the
  turn has more than 32 ticks to go (a processor kept to short turns compared its state some 25,000
  times a frame and passed over nothing); compiled code is revived when the same code is loaded
  again; and the blitter's Z, stepped where nothing reads it, is stepped once at the end, with the
  commands used most compiled apart. On a Retroid Pocket 5's Cortex-A55 (1.8 GHz, the RK3566's
  core) the last of these made four of the eight 10 to 20% faster in Fast, and on a Retroid Pocket
  Nova's Cortex-A510 the first two made one 26% faster and another 9%. The README's table is from
  before them. After those: a wait found is kept into the turns after it (a turn that begins with
  the processor as the last one left it, its code unchanged and every place a round reads, noted
  by the interpreter going round once, holding what it did, is passed over at once: 38 to 65% of the
  DSP's turns in three of the eight); and the sound port's word strobe, while the port runs on its
  own clock with none of its interrupts asked for, is worked out when it is read instead of being
  an event at every word (one cartridge, which sets the fastest word clock, ended nine turns in ten
  at that event). On the Cortex-A55 the cartridge with the fast word clock went from 95 to 150
  frames a second, and two others are 3% faster. The strobe's change alters the sound of two
  cartridges (two releases each) a little, the DSP's turns no longer being cut at every word, and
  nothing else. Then the recompiler's blocks were linked and waits looked for only at loop heads
  (below): every one of the eight is faster on the Cortex-A55, from under 1% to 32% (that cartridge from
  150 to 198 frames a second, another 22%, another 14%), with nothing it does changed.
  After those, with every picture and sound as it was: a line whose columns are each a whole number
  of the buffer's pixels converts CRY four pixels at a time, none waiting on the one before (the
  same-as-before check was a chain of dependent loads and mispredicted branches on an in-order
  core); an unscaled bitmap of 1, 2, 4 or 8 bits a pixel, neither added nor reflected, goes
  through the palette in a loop of its own; the 68000 reads the cartridge directly instead of
  through the bus's dispatch; and the blitter's row loop also takes fills from the source data
  register, shaded copies (only without the 2x picture, which notes shaded pixels apart) and
  shaded fills, with the pattern fill compiled apart (in the general copy its new choices cost
  every pixel of one cartridge's 97 million-pixel pattern fills). On the Cortex-A55 all eight are
  faster: 2 to 8%, and one 21% (160 to 193 frames a second).
  Then, again with every picture and sound as it was: a row of a fill that is the same in every
  phrase is written as that phrase over and over, and an unshaded copy as one move of its bytes, the
  steps each phrase takes counted for the row; and a line sampled from a source by A1's increment
  (rotated or scaled) into a row or column of A2 goes through a loop of its own for each pixel size
  and command, A2's pixels a fixed step apart instead of each one's address worked out. On the
  Cortex-A55 one cartridge went from 125 to 153 frames a second (22%), another 13%, another 4%, and
  none of the eight is slower beyond noise.
  And a wait carried into the next turn is known to be the same by a count of the changes made to the
  processor from outside it (its bus reads and writes, interrupts), the only way it can change between
  its turns, instead of by comparing and copying the whole processor every turn: five of the eight 3.5
  to 5.7% faster on the Cortex-A55, the rest unchanged.
  A scaled bitmap's pixel, written as it is, has its colour found once for all the line buffer's
  pixels it covers (the slowest of the eight 1.3% faster). Converting CRY sixteen pixels at a time with
  NEON table lookups was slower on the Cortex-A55 (the three tables need more vector registers than it
  has), as was skipping a RISC processor's turn when the 68000 brings it to a time it has reached.
  Counting the bus and the RISC pipeline as a console's probes have them (open questions 7, 11, 19,
  28 and 55) costs Fast on the Cortex-A55 6 to 9% on four of six cartridges timed, and two are 5 and
  11% faster for what they now do. That is with a block's first pipeline wait worked out in its
  compiled code (a call for it cost up to 20%), the 68000's bus cycles looked up from where each
  processor last looked, and a wait's round taken from its first time round, with its first
  instruction's wait put as the loop leaves it rather than as the code before left it.
  Charging the DSP's taking of the bus as the second console probe has it, and bitmaps 4 ticks a
  phrase, left five of the six within 2% on the Cortex-A55 and made one 10% faster. The two RISC
  processors holding each other off made three of them 3-4% slower there, the record of each's
  time on the bus, not the waiting.
- **Recompiler:** registers are kept in memory and each block ends at a jump. Blocks are set aside
  dormant with the words they were made from and revived when those words come back, as arqGBA's
  recompiler does. Compiled code is entered once a turn, as arqGBA's is, and goes from block to block
  without the run loop: a block's known exits are linked to the next block, and a jump through a
  register looks its target up in a table, both only while the turn has time left and no store has
  asked for the run loop. Waits are looked for as arqGBA looks for idle loops: a loop whose turns keep
  ending inside it has its head compiled to leave for the run loop once a turn, and there the
  interpreter goes round it once without keeping anything (the processor is put back as it was, so
  turns end where compiled code ends them); one that comes back as it began is passed over by whole
  rounds. Before, a block with no stores went back to the run loop after every run to be watched for
  a wait, which is why linking alone was no faster. Each block's most used registers in host
  registers, and flags left unstored where they are set again before anything sees them, were built
  and tried with linking and were not faster beyond noise: blocks are too short for the loads and
  stores saved to outweigh those added. A table of waits found, to know one again without going round
  it, was slower (it was rarely the same wait), and so was going round twice to let the loop settle
  first. Compiled code is not used while an interrupt waits on a multiply-and-accumulate run or while
  single stepping.
- **Without the recompiler** (a host that gives no memory for code: iOS and tvOS, a console's
  sandbox) the RISC processors ran an instruction at a time, most of the work. They now go through a
  loop of their own (`src/riscplain.inc`): each instruction in the local RAM is worked out once and
  kept until the RAM under it is written, the flags and the clock stay in the host's registers while
  it runs, and a wait is passed over by whole rounds. A wait here is told from the instructions, so
  that it is exact in every mode: a loop that stores nothing, reads nothing outside the local RAM
  but the blitter's status, and whose every round can be told from its instructions to do the same
  as the one before; the rounds that lead up to that are gone round an instruction at a time. In
  Fast ten cartridges came out 1.8 to 4.5 times as fast on a Mac, 2.6 on average, drawing included,
  and 1.7 to 3.6 times on 64-bit ARM Linux, 2.4 on average; the recompiler is still about 1.3 times
  as fast as this. Every turn ends at the instruction the interpreter would end it at, so no picture
  or sound changes. Waits on the main RAM are gone round: what a load there costs, and costs the
  others, depends on when it comes.
- **Blitter fast paths.** A fill with the pattern or the source data, and a copy with nothing to
  test (shaded or not), go along a row in a loop of their own (written whole where every phrase is
  alike). Lines sampled by A1's increment into A2 (compared, clipped or shaded or not) have a loop of
  their own without the 2x picture. Everything else (lines drawn with the increment, Z-buffered
  spans, sampled lines with the 2x picture) goes a pixel at a time through the full loop, which has a
  compiled copy of its own for each of the eight commands programs use most there.
- **Line output:** each line's buffer is filled and converted whether or not it changed (CRY four
  pixels at a time when each column is a whole number of buffer pixels).
- **Run-ahead and rewind.** A state is 2.1 MB and saves or loads in under 0.1 ms on the mini PC, so
  one frame of run-ahead costs what the extra frame does: about twice a frame's time. On the RG353M
  that halves Fast's 80 to 158 frames a second, below full speed for the slowest cartridges. (A
  state load drops the RISC processors' compiled code; keeping it when the RAM it was made from is
  unchanged was tried and made no measurable difference.)
  A second start, a state loaded back after every frame and two frames of run-ahead each leave the
  same picture, RAM and state as a plain run: all 93 cartridges over 900 frames in Fast on x86-64
  (December 2026).
- **Exact and Balanced on the recompiler.** Done: they run the RISC processors' compiled code,
  which ends a turn at the instruction the interpreter would (a check before each instruction, and
  a jump not taken ends the block, as it ends the interpreter's step), so what they show and play
  is the same as interpreted: all 93 cartridges in all three modes on x86-64 and ARM, and the discs.
  On a Retroid Pocket Nova's Cortex-A510, one run at a time over 3,600 frames, Balanced became 1.5 to
  2.2 times as fast on eight of nine cartridges and Exact 1.1 to 2.2 times (the ninth does little on
  the RISC processors). On an RG353M three discs in Balanced went from 38 to 50 frames a second in
  1.2 to 74 to 91, and in Exact from 21 to 49 to 27 to 86. Since then there is four times the room
  for compiled code (16 MB a processor, used only as it fills): one cartridge that loads code all the
  time ran out of it 369 times in 45 seconds of Balanced and compiled a million blocks, and over a
  minute is now 15% faster in Balanced and 20% in Exact on an RG353M, for 16 MB more memory. Tried and not kept: passing
  over waits by whole rounds as Fast does (it changed the pictures of 3 cartridges in Balanced and 8
  in Exact), and passing over a jump to itself exactly while interpreting turns under 16 ticks (both
  exact, but 2 to 9% slower).

## Enhancements

Each leaves the console's memory and timing as they are: only what is shown changes, so states,
replays and the link cable are unaffected and it can be turned on and off at any time.

- **Scaling the picture.** Made: the standalone app's Sharp, Smooth, Sharp Smooth and SGSR filters
  and integer scaling, and the frontend's shaders through the libretro core.
- **Drawing at twice the resolution.** The graphics processor works out a polygon's edges and hands
  the blitter whole-pixel spans, so a polygon drawn at 2x is the same as one scaled up: its edges
  gain nothing. What can gain is what samples a picture in finer steps than the screen keeps: a blit
  that walks its source (a texture) and an object the object processor draws smaller. A count over the
  cartridges' first minute found texture walks in about 15 of them, most of the 3D ones, and objects
  drawn smaller in about 15 more; the discs' first minute is their own video. Made: the Resolution
  option (`jagrun -2`, README). Left: a texture the graphics processor draws itself is shown as the
  console's, enlarged; a pixel the 68000 or a RISC processor overwrote with the value it had keeps
  its record; after a rewind or an older state is loaded, a texture is the console's until it is drawn
  again (run-ahead keeps its record); a texture kept as a strip is sharpened one way only; the 2x picture's cost on the
  slower handhelds (its textured surfaces are sampled once the field is done, on up to four threads,
  the CPU Threads option, which on an RG353M takes two test scenes from 17 to 31 and from 53 to 65
  frames a second, so the slowest are still below full speed there; sampling them on the GPU gave the
  same picture but was slower on every device tried, and is kept on the `gpu-2x-sampling` branch);
  and the standalone app's own scaling filters at 2x.
- **Texture dumping and replacement**, once there is a 2x picture to put them in.
- **Shading at more than eight bits.** Not planned: the blitter's intensity is eight bits whole and
  sixteen of fraction, but a 24-bit picture shows no more than the eight, so keeping the fraction
  changes next to no pixels.
- **Widescreen.** A game's view is set by its own code, so a wider one means changing each game;
  not planned for the core.

## The rest of the family's kit

- **The shared 68000's split form** (`M68K_SPLIT`) is worth timing here: it is said to halve the
  memory `src/cpu.c` takes to compile (about 1.6 GB now).
- **Sessions in the disc reader.** `libretro/libretro.c` reads a cue sheet's `REM SESSION` lines
  itself; they belong in Arqulators' disc reader, with the gap between sessions.
- **Cheats, achievements' memory map checked against a real set, rewind and run-ahead** in the
  app (states are already whole and deterministic).
