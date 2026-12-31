# Open questions

Arqulation's rule is that the manufacturer's documents come first, then objective tests on the
hardware, that other emulators and FPGA cores are not evidence, and that no disagreement between
sources is settled quietly. This file is where arqJAG's are reported. Each entry says what the
sources say, what the code does now, and where the code is. **Every one of them is waiting for a
decision or for a test on a real console.**

The sources read here: the Jaguar Technical Reference Manual (revision 8), notes made from Atari's
later developer notes and from the chips' design netlists ("the netlist notes" below means those
notes' reading of the netlists, not a reading made here), Atari's Jaguar Console Hardware Release
Notes (1995: the controller ports and what plugs into them), and what the console's own programs do
when run: the boot ROM, the CD unit's ROM, retail cartridges and discs. A program that only works
one way is taken as evidence of how the hardware behaves, and each entry that leans on one says so.
One developer has timed two probe programs on an NTSC Jaguar: a set of bus probes (68000 loops,
blits and RISC loops, timed by VC) that `tools/hwtime.c` runs here beside the console's figures,
and a program that times the 68000, the DSP and the blitter under the object processor's loads
with Jerry's timer, which runs here as it is (56).

## Where a source was not followed

1. **Graphics processor object and YPOS.** The manual has the object act only on the line its YPOS
   names (7FF for every line). Atari's own corrections say twice that the field doesn't exist (the
   Appendix's programming tips, item 7, and its answers on documentation bugs: bits 0 to 2 are the
   type and the rest data for the interrupt routine; put branch objects before it to choose the
   line). A public demo written for the console leaves YPOS at 0 or 1, reaches the object through a
   branch object on one line, and shows nothing unless the interrupt comes on that line. The code
   raises the interrupt on whichever line the object processor comes to the object.
2. **Stop object.** The manual has a stop object stop the object processor and interrupt the host.
   A retail cartridge ends its list with a stop object whose bit 3 is clear and treats an object
   processor interrupt as a fault; others end theirs with bit 3 set and wait for the interrupt. The
   code interrupts only for a stop object with bit 3 set (`opRun`, `src/tom.c`).
3. **Blitter inner count of zero.** The manual: a count of 0 is 65,536. The netlist notes: the
   outer count of 0 is 65,536 lines, but an inner count of 0 is one step of the loop. The code
   follows the netlist notes (`blit`, `src/blitter.c`). The netlist itself (the MiSTer core's
   translation of it: INNER.NET ends the inner loop when the count is 0 or underflows, tested after
   each write; OUTER.NET counts the outer loop down as each line starts) does the same.
4. **The order of the blitter's 64-bit data registers.** Nothing read here says outright which
   long of the pattern, source and destination data is at the lower address. The code has the low
   long at the lower address, with the high long the first into memory: Tom's other 64-bit
   register (the object the object processor has latched) is read least significant part first, the
   netlist notes put a single pixel's data in the low long, and a public blitter test cartridge
   passes this way and fails the other (`blitWrite32`).
5. **Stopping a RISC processor from outside.** The manual: only the processor itself can clear
   its GO bit, though any processor can set it. The code lets a write from the 68000 clear it
   (`RISC_CTRL` in `src/risc.inc`). In the netlist any write to the control register loads GO
   from bit 0, whoever makes it, and Atari's hardware bug list says the processors "may not be
   reliably stopped once they are running by anybody but themselves": the rule is a warning about a
   bug, not something the chip refuses. Nothing run here has been seen to depend on either.
6. **The serial port's edges.** The manual's text has the right word received go to its register
   after the falling edge of the word strobe and the left after the rising edge; its timing diagram
   has the left word sent while the strobe is high, which ends at the falling edge. The CD unit's
   program takes its interrupt on the falling edge and builds each long of a disc's data from
   F1A14C (high half) and F1A148 (low half); the data only comes out whole if F1A148, the left
   register, is the one just filled. The code follows the diagram: a left word, then the strobe
   falls; a right word, then it rises (`jerrySerialIn`, `src/jerry.c`).

## Where a choice was made with no source to settle it

7. **How long a blit takes.** Two clock ticks for the write of each step of the inner loop and two
   for each read (source, destination, the two Z reads, the Z write), one more in a step that reads,
   to turn the bus round from reading to writing (the manual), and between lines a tick for each of
   the outer loop's states the blit asks for (the netlist's OUTER.NET: A1's fractional step, which
   goes on to A1's step, A1's step, A2's step; none, and the next line starts at once); a step is a
   pixel, or a phrase in phrase mode. Two ticks is the netlist notes' length of a memory cycle on an
   open page of the RAM. Opening another page (a row of 2K) costs 3, 5 or 7 ticks more (the manual),
   chosen by the DRAM speed in MEMCON1's bits 5 and 6 as the netlist notes have it; a blit counts a
   row opened each time one of its accesses goes to another row than the last access did, so a copy
   between two rows far apart opens both at every step. The object processor is above the blitter on
   the bus: a blit is made longer by its share of each line (19) and by opening its row again after
   it. A RISC processor at its normal priority is above a blit at normal priority and goes in
   between two of its cycles (the netlist notes): each RAM access it makes while a blit is under way
   makes the blit a cycle and a row opening longer. A blit with BUSHI set is not slowed by them, and
   does not hold them off either, which the manual's order would have it do. The RAM's refresh is
   above it (55). The inner loop's own states are not counted. Timed on a console (56), once each
   side's time for a blit with nothing to do (a fill of one pixel) is taken off: fills and copies
   of 320x100 pixels, 8 and 16 bits, within 6% of the console's time, copies of 64x64 within 1%,
   blits of lines a phrase wide (8x100) within 4%, and fills of 64x64 13% short. With a fixed four
   ticks between lines, as before, the lines a phrase wide took about twice the console's time and
   the 64x64 fills 2% more; what is still short is likely the inner loop's start. The blit's work is done whole when it is started, and nothing sees it half done;
   for its time the blitter reads as busy, the 68000 (below it on the bus) is stopped unless an
   interrupt has raised it above the blitter (53), and the graphics processor (above it, by the
   manual's order of bus priority) goes on running, with the blitter's interrupt at the end. A
   disc's program starts a blit from its interrupt routine and has to be back in time for the CD
   unit's next interrupt; with the graphics processor held for the blit it lost data. The public
   wireframe demo's own time bar, which clears its screen with one long blit, stayed off the picture
   with four ticks between lines and came onto it at three; at the netlist's rate it may show.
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
   and shading and Z step once a phrase with lane 3 the leftmost pixel (54). Not modelled: the faults
   the manual lists for the blitter beyond the two the code has (pointer registers read at the
   wrong addresses; A2's Y-add tied to A1's), a blit stopped by the collision logic, BUSHI.
10. **ADDDSEL** adds the source to the destination as signed offsets, the intensity and each of a
    16-bit pixel's two colour fields stopping at their ends; **BCOMPEN** uses the lowest bit of a
    source pixel wider than one bit. ADDDSEL was checked against nothing. For BCOMPEN, the manual
    has the bit chosen from the source data register by a counter that starts again with each
    line, patterns up to eight pixels wide, and whole phrases only with 8-bit pixels; a translation
    of Tom's netlist into an FPGA core (the MiSTer Jaguar core) takes it from the low byte of the
    aligned source data, the bit picked in pixel mode by the inner counter's low three bits (with
    `big_pix`, through a register stage) and in a phrase of 8-bit pixels lane by lane. For a source
    of one bit a pixel, how fonts are drawn, that comes to the same pixels; it differs for a wider
    source. Of the 93 cartridges only one blits with BCOMPEN from a wider source (about 1,100 blits
    in 3,000 frames, the source not read), and its mask byte is always 0, so every rule paints the
    same; the code is left as it is until something shows the order. The other emulator's test of
    it (a source byte at the phrase's first address, read in phrase mode) expects that byte to be
    the mask. The netlist takes the last one: source and destination are both at pixel 0 there, so
    the source is shifted by nothing (ACONTROL.NET) and the comparator has the phrase's low byte
    (DATA.NET), which is 0 in the test, and a console would paint none of its pixels.
11. **RISC instruction times.** One tick an instruction, and the pipeline's waits (the manual's
    scoreboard and the netlist notes): two ticks for an instruction that reads a register a load
    just before it is bringing; one for one that reads the register the instruction before it writes
    back, or reads two registers while a write-back is pending; one for a conditional jump, ADDC or
    SUBC after an instruction that set the flags; one for a load or store after a load or store.
    MOVEI takes three, an indexed load two more and an indexed store one, a jump taken refills the
    pipeline, DIV takes 16 of its own and an interrupt 6. A console runs a loop of four instructions
    in the chip's own RAM, a jump taken among them, in seven ticks (56), and so does the code; with
    the netlist notes' earlier figures (two ticks for an ALU result, three for a load) it took ten.
    A load or store outside the chip takes 9 or 6 ticks, and first gets the bus from the 68000: the
    rest of the 68000's cycle under way, and, if the 68000 has had the bus since, 8 ticks to hand it
    over and the 68000 held 7 ticks (from the graphics processor) or 28 (from the DSP) when it wants
    the bus back in that time. These were fitted to a console's times for a loop of loads from RAM
    run beside a 68000 loop in the cartridge (56), with the DSP, whose bus is sixteen bits wide,
    taking 6 ticks more a transfer, two for a long, and come within 2% for the graphics processor
    and 5% for the DSP. The second probe program has the DSP read RAM eight times running while the
    68000 runs in RAM: 17.5 ticks a read on the console, against 40.6 in the first program, the
    DSP's instructions otherwise alike. With the hand-over and transfers charged there too, they
    took 39 ticks here; so the DSP's hand-over and transfers are charged only after a cycle of the
    68000's to the cartridge, and there a read takes 19, the 68000's time beside it within 3%. Why
    the cartridge matters is not known (its cycles are longer, 18 ticks to the RAM's 10, but that
    alone doesn't make the difference); the rule only covers both programs. The second program has
    no figures for the graphics processor, which keeps the first program's rule. The DSP is above
    the graphics processor on the bus (the netlist notes, ARB.NET), and neither takes it in the
    middle of the other's access: each waits for the other's time on it, from its turn to ask (when
    it may still be waiting for the 68000's cycle) to the end of its access, and the DSP is run
    first in each of the machine's turns so that the graphics processor finds the DSP's times. With
    the two reading RAM beside the 68000 loop, the console's graphics processor gets a third fewer
    turns than alone and the DSP 4% fewer. Each waiting only for the 68000, both got more turns here
    than alone (the 68000 was held off more), the graphics processor twice the console's. Holding
    each other off brought them to 1.14 and 1.06 of the console's turns (the probe's figures as
    measured now). The bus handed from one to the other, when the other has had it since this one's
    last access, now costs 8 ticks, as from the 68000: no figure from a console gives it, and with
    2 to 12 the turns swing either way (the graphics processor's from 0.88 to 1.26 of the console's),
    so the probe doesn't settle it; at 8 they are 0.96 and 0.90, and the 68000's time 0.97. Neither
    probe with one RISC processor moves. The DSP's loads and
    stores to Jerry's registers outside its own space wait out the object processor's time on the
    line as well (56). A cartridge's demo whose pace is known from a filmed console (4.0 fields a
    picture) went from 3.7 to 3.55 with the DSP's reads cheaper, to 3.58 with the two holding each
    other off, and to 3.79 with the hand-over between them (3.57 in Fast, whose longer turns have
    them change places less often; any cost from 6 to 12 gives 3.79 to 3.85). Where the 68000 is in an interrupt routine (53) the graphics processor still
    takes the bus from it here, which the netlist says it doesn't (53). A load or store to the RAM also waits out the rest of the object
    processor's time on the line if it falls in it (19), and opens its row if the last access to the
    RAM by any part left another one open (7), which every access after the object processor's time
    does. The two RISC processors' accesses are counted in the order they are run, the DSP's turn
    first, which outside Exact's short turns is not the order of their clocks to the tick. The high
    long register being overwritten by any outside load (one of Tom's listed faults) is not
    modelled.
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
    latches are set the same way, only while that interrupt is enabled, running or not: the
    netlist's latch takes the request ANDed with its enable and nothing else (INTER-UA.NET), and
    its sources are pulses, so a request made while the interrupt is disabled is never kept.
    Atari's notes add that a processor has to be running for its interrupts to be served, which is
    a different thing. The programs agree. A cartridge's sound program enables a timer's interrupt
    while its main code is still in bank 0, the handler's, and only then moves to bank 1 and sets up
    the handler's registers; with the timer's request from long before kept, the handler ran at once
    with them unset, jumped to nothing and the game was silent from then on. Cartridges force
    interrupt 0 on a stopped processor and then start it with that interrupt enabled, and must not
    get it. A sound program several cartridges share enables the serial interrupt in its first
    instructions, before its handler's registers are set up, after the serial port has been
    interrupting all through its loading, and with one of those kept it never comes back from its
    first interrupt. Until December 2026 a stopped processor kept nothing at all here; keeping what
    comes while it is stopped with the interrupt enabled changed one cartridge's Exact and Fast runs
    (things a few pixels apart in play) and one disc's menu fades, and nothing else of the 93
    cartridges and 28 discs, so none of the cases above is one. A write of 1 to a RISC processor's
    interrupt mask does nothing, as the manual says (programs write it).
17. **Scaled objects.** The vertical remainder is read as eight bits at 16 to 23, three of them
    whole. Each line of the display takes one from it, and while it is below zero VSCALE is added
    and a line of the object is used up. The horizontal scale starts each line with a remainder of
    one whole pixel.
18. **The display's lines.** A line is one of the display's while a latch is set: set in half line
    VDB, cleared in half line VDE, and cleared otherwise only while the video is off (the netlist
    notes). With VDE past the last line, as Atari told programs to set it, the object processor also
    runs on the next field's lines above VDB. With a range from VDB to VDE instead, which the code
    had, a fighting game's title screen stopped for good in Balanced; with the latch it runs its
    attract mode in every mode. Before the list's address was read as the console reads it (19), the
    latch had three cartridge images of another fighting game and a golf prototype show no picture.
    On each line the object processor starts when the horizontal count reaches HDB1 or HDB2,
    whichever comes first, and the video interrupt comes in half line VI when the count reaches HDE
    (both the netlist notes); bit 10 of HDE, the half of the line, is not compared with the half
    line VI is in. A racing game's vertical blank routine restarts the graphics processor by writing
    its flags and then stopping it, without waiting for it, while the object processor still runs
    (VDE is past the last line): with the video interrupt at the start of half line VI and the
    object processor at the start of each line, an object processor interrupt fell between the two
    writes and left the processor's interrupt mask set for good. Lines start on even counts of VC
    only, so an interlaced display is shown as its fields one after another. VC's bit 11, the
    field, turns over at the end of every field, interlaced or not (the netlist's VID.NET, which
    has no other condition on it). The picture is what
    lies between HBE and HBB and between VBE and VBB. A program may change the pixel width part way
    down the picture: the picture is made as wide as the narrowest pixel the field before used, and
    each line fills it at its own width (`showLine`).
19. **The object processor's time.** It takes the bus from the 68000 for as long as its list takes
    on each line, and for no more than the line: a list with no end is cut off there and begun again
    on the next line. The netlist has it go on instead, since the object processor goes back to the
    list's start only from a stop object. It is above every other master (the manual's bug list says
    none may be put above it) and keeps the bus for its whole run, its objects' RELEASE bits clear
    as programs leave them: a RISC processor's access to the RAM in that time waits for the end of
    it (11), and a blit is made longer by it (7). Its address counter holds bits 3 to 21 of the
    address: a link, or a step to the next phrase, changes only those, and the top two stay as the
    list pointer was written (the netlist, OB.NET). A list begun in the cartridge goes on in the
    cartridge. Three cartridge images of a fighting game and three of a golf game start with the
    pointer on a list of their own ROM whose first object links to 2000: on a console that is
    802000, an object of type 5, which stops the list. Read from RAM instead, the list ran into the
    68000's vectors and round them for the whole of every line, the 68000 got a twentieth of the
    bus, and the games showed no picture or stopped as soon as anything else took the bus from it.
    The RAM's refresh (55) done in a line the object processor has whole is done inside its time:
    the two take no more than the line. A phrase of a bitmap's data takes 4 ticks: both probe
    programs (56) have a 320x200 bitmap of 8-bit pixels cost the 68000 that much a phrase (3,
    before, made it 0.7 of the console's cost), and it is how long the manual gives the object
    processor to write the phrase's eight pixels into the line buffer, two a tick. Bitmaps of other
    depths were not timed, nor is it known whether the bus is held while pixels are written or only
    while phrases are read, so 4 is taken for every phrase. With three such bitmaps on the same
    lines the second program stops on the console, its 68000 given no time at all (more than the
    object processor can do in a line, by its author); here it goes on.
20. **Jerry's timers** stop for a period under 16 ticks, and Tom's programmable timer never runs
    faster than that. This keeps a wrongly set timer from taking all of the time; the real limit is
    not known here.
21. **The DACs.** F1A148 is taken as the right channel and F1A14C as the left (Atari's own equates
    for the DACs: `jaguar.inc` has R_DAC at F1A148, "Swapped on Purpose!", and L_DAC at F1A14C,
    beside LTXD at F1A148 and RTXD at F1A14C; the manual's register list names them the other way,
    so the console's wiring puts the serial port's left word on the right speaker), written
    values are heard at once (not at the next word clock), and sound is silent until the mute bit
    (JOYSTICK bit 8) is set. For data received the code has F1A148 as the left word (entry 6), so
    one of the two is likely wrong about which ear a CD's sound comes out of. A DAC takes the low 16
    bits of what is written, as a signed sample, and the high half is ignored: a homebrew sports game
    writes longs with a second sample in the high half and a racing ride prototype longs with
    nothing in particular there, and taken as a 32-bit value clamped to 16 bits both came out as a
    tone at full scale. Every program whose high half was its sample's sign sounds the same.
22. **The EEPROM** (a 93C46, 64 words) is clocked by any access to F14800-F14FFF and selected by
    any to F15000-F15FFF. Its data out is bit 0 of the joystick register. Its data in is D0 of a
    write to F14800-F14FFF: a retail cartridge's routine writes each bit of a read command there
    (8001, 0003, 0006, ... : the start bit, the opcode 10 and the address, each the value shifted
    on by one) and then reads F14800 and the joystick register in turn for the word. A read of
    F14800 clocks the EEPROM with the last bit written. (Data in was first taken from bit 0 of the
    joystick register, which no cartridge's command ever reached: none was read.) Some aftermarket
    cartridges send commands with 8 or 10 address bits, so have a 93C66 (256 words) or 93C86 (1024
    words). Each reads its EEPROM before it ever unlocks it, so the size can't be learnt from its
    commands in time: those programs are known by a CRC of their first 64 KB of code, and are given
    the larger part from the start. One sends reads with 8 address bits for addresses above 127, so
    256 words, not a 93C56's 128, are taken for 8 bits. Any other program starts with a 93C46 and is
    given a larger one if its first unlock comes with 2 or 4 more clocks than a 93C46 takes; what it
    read before then came from the smaller part. `src/jerry.c` (`eeClock`, `eeSelect`), `src/jag.c`
    (`jagSetEeprom`). Atari's own EEPROM driver (`eeprom.s` in the SDK) works the chip the same way:
    each bit of a command written to F14800, a read of F14800 then the joystick register's bit 0
    for each bit out, any access to F15000 to select; and after a write it waits 11 ms rather than
    reading the chip's ready state, which "can't be relied upon in our case".
23. **The second controller's** row select is taken as bits 7 to 4 in the reverse order of the
    first's, as Atari's hardware notes have it ("a mirror image of the codes for port 1").
24. **Starting without the boot ROM.** The machine is left as the boot ROM, run here, leaves it
    when it starts a cartridge: supervisor mode with the stack at 4000, VMODE 06C1, MEMCON1 1861
    with the cartridge's width bits, MEMCON2 35CC, the video registers it sets for NTSC or
    PAL, and JOYSTICK 8107: sound on (bit 8), and the last row of its look at the pads. That was
    read as the 68000 fetched the first instruction of four cartridges, NTSC and PAL. Guesses: the
    object processor is off until the program gives it a list (the boot ROM leaves its own list
    showing), RAM is zero, and a program loaded into RAM gets the stack at 200000 and sound on
    (JOYSTICK 0100), as one that never writes the register would otherwise be silent (`jagPower`,
    `src/jag.c`; `tests/boot.c`).
25. **A cartridge image without its first 2000 bytes** (some are kept that way: the boot ROM's
    check data and the header are missing, and the file is that much short of a power of two) is
    loaded with its code at 802000 behind a header made for it (`jagLoad`, `src/jag.c`).
26. **The wave table ROM.** The tables are made from formulas (`src/jerry.c`) that give the
    console's numbers for six of the eight: sample n of 128 at angle n + 1, truncated; the triangle
    512 a step from the middle less one; the amplitude-modulated sine scaled by (n + 1) / 100; the
    sine and second harmonic at half scale each; the spike 8192 a step less one; the chirp a sine
    rising linearly from 1 to 31 turns a table (one sample a step out). The two noises are no
    formula's, so they are noise of the same loudness and spread. Tables made only from the waves'
    names sounded close for a plain tone but not for a program that makes its instruments by
    frequency modulation through them: the different numbers turned its tones to hiss.
27. **The 68000.** Every interrupt is level 2 through vector 64 (the manual). The acknowledge is
    taken as an ordinary bus cycle of four clocks, Tom answering with the vector. TAS writes its
    result back: cartridges keep their busy flags with it. A word or long access, or an instruction,
    at an odd address takes an address error only with the Address Errors option; otherwise bit 0
    of the address is left out. No cartridge or disc here is known to need it. The option runs a
    second copy of the 68000 (`src/cpufault.c`), built with the shared core's address errors and one
    function an instruction, which those need to compile in reasonable memory; on an RK3566 it is
    3 to 12% slower than the usual copy, which runs with the option off.
28. **How long the 68000's bus cycles are.** The manual has one timing diagram, a ROM read by the
    68000: Tom takes a tick to see the address strobe, a tick to decode, gives the memory its cycles
    and then sends the acknowledge. With the 68000's own rules (the strobe a clock into its cycle,
    the acknowledge looked for once a clock, a clock and a half after it is seen) the code makes a
    ROM cycle 18 ticks at the speed MEMCON1 is reset to (16, 14 and 14 at the faster ones, 10 at the
    test speed), a RAM cycle 10, and a cycle to Jerry 14 at the usual IOSPEED (26, 18 and 12 at the
    others), against the 68000's bare 8 (`src/cpu.c`). The boot ROM leaves MEMCON1 at 1865 for the
    cartridges tried, which is the ten-tick ROM. A RAM cycle that opens another row (of 2K) takes 3,
    5 or 7 ticks more by the DRAM speed, to the 68000's next odd tick, and a write to RAM two ticks
    more than a read: its data strobes come a clock after its address strobe, and the RAM waits for
    them. A write to Jerry is taken not to wait for them: with it, one of the four cartridge images
    below starts its sound processor where the first interrupt finds the registers unset. Timed on a
    console (56), the 68000's loops of registers only, of RAM reads and of RAM writes, from ROM and
    from RAM, and its sums of ROM at each of MEMCON1's four speeds, each take 1.5% to 4% longer
    there than here; the probe program's own vertical blank routine (its controller and sound work),
    which runs in every field the loops take, is about 4% of a field, and the loops' differences
    between one another come within 0.5%. Not known: Tom's own registers and the graphics
    processor's RAM, taken as 8. What the programs say: four cartridge images share a sound program
    that enables the serial interrupt before the registers its handler works with are loaded, so its
    first interrupt has to miss about 260 ticks in every 1280, and where it falls is set by the
    68000's time since the port was set going. With ROM cycles of 8 ticks two of the four die there;
    with 10, 12 or 14 one does; with 20 one does, whatever RAM and Jerry were given; with 18 none
    does, with RAM at 8 or 10 and Jerry at 8 or 14. That settles 18 for ROM as far as four programs
    can and says nothing about the others. A 68000 program run from the cartridge is less than half
    as fast as the bare figure made it: two demo cartridges that showed their title within 25
    seconds now take about 75.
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
    phrase around it is not known. Nothing was measured on a console. Only the low 24 bits of an
    address go out, and whether it is in the chip's own space is told from them: the netlist notes
    decode it from bits 15 to 23 and nothing above. A disc's sound program reads and writes the
    DSP's flags at 80F1A100; taken as outside, the write that ends its interrupt routine cleared the
    interrupt mask at once instead of an instruction later, and once the bus's timing (7, 11, 19)
    was counted the routine's return went astray and the disc showed nothing.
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
    number of sessions, 70 the converter's mode, and 50 the lid, from Atari's CD BIOS (its disc
    change routine): the answer is 03xx with bit 0 set while the lid is shut, and stop answers 0402
    while the drive isn't ready (the lid open, or no disc). A session that isn't there answers 0400.
    The mode's low two bits are 1 for single speed and 2 for double, and bit 3 is CD-ROM data (the
    ROM's own mode routine makes it so). An answer comes 0.3 ms after its command, and a disc asked
    for starts to play then: the drive is a processor of its own at the end of a serial bus (the
    unit's schematic), but no document gives its times. The programs bound it. It can't be at once:
    the read routine discs share takes any answer it finds waiting as a seek's, and a disc that
    pauses the drive as it starts a game waits for the pause's answer with the 68000; with the
    answer there in the same tick, that routine, still at work on the last block, took it, and the
    disc stopped there for good. Nor much over 0.75 ms: Atari's CD BIOS leaves an answer unread when
    it sets the mode, and its read, as soon as that after, drops one only if it has come (at 1 ms
    some ten discs stopped). Guesses: the 0.3 ms; no seek or spin-up time beyond it; the answers to
    04, 05, 18, 51 and 70 are from memory.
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
    itself. Newer versions of chdman put a "SESSION:n" entry (tag CHSE) among a CHD's track
    entries, before a session's first track, and the core reads that (`chdSessions`); a CHD from
    chdman 0.285, which writes none, takes the header route. A CHD with such an entry added by
    hand before its third track gives the same pictures as its cue sheet.
    Four kinds of image that Arqulators reads are left out on purpose. An `.iso` has neither
    sessions nor audio tracks, and an `.ecm` by itself is read as one data track (a cue sheet
    whose files are stored as `.bin.ecm` opens). A `.ccd` or `.mds` can describe two sessions, but
    Arqulators opens only those with one, and there is no real two-session file of either kind to
    test a change with.
    Not tested: achievements in RetroArch for a cartridge opened as a whole `.zip` or `.7z`. The
    core opens archives itself, so RetroArch has only the archive's path to identify the game by
    (from its source), and probably won't find it. One named inside the archive, as playlists name
    them, comes to the core as RetroArch read it and should be found.
39. **Not done, or guessed.** The subcode (its interrupts and data registers), data errors, a
    seek and spin-up times are not made. The unit's schematic brings data errors (CD_ERR) and
    the subcode (SUBCD) into Butch, and Atari's factory test reads both through it, but no document
    here gives their registers. A disc can be changed while the unit runs (the libretro core takes
    an .m3u list of discs, swapped with the lid open). Atari's CD BIOS shows how a disc sees that
    (entry 35): the drive answers command 50 with the lid's state and stop with 0402 while it isn't
    ready; the unit's schematic puts the lid switch on Butch's DOOR pin, and Atari's test notes
    hold the drive in reset while the lid is open. So with the lid open the drive stops what it
    was doing and has no disc, a request for the table of contents gets the answer it gets with
    none (0400), and with the lid shut it has the new disc's table for whoever asks again. The
    low byte of the lid's answer is not known (0 here). The unit's ROM
    never reads the subcode's data, and none of the 28 discs, run for 9,000 fields each with buttons
    pressed now and then, read or wrote any of the subcode's registers or anything past BUTCH + 2C,
    or sent the drive a command not listed in entry 35; no disc in the set comes on more than one
    disc. So nothing here would show whether a layout made up for the subcode was right, or whether
    the guess at the lid is.
    The unit's save memory is a 93C46 (64 words) at BUTCH + 2C, worked through the low word
    by the unit's ROM. No document here describes it, so it is made as the ROM uses it: bit 0 the
    chip select, low for selected (the ROM writes 0, 1, 0 to it before each command), bit 1 the
    clock (a bit goes in when it rises), bit 2 the data in, and bit 3 the data out, read after each
    of a read's 16 clocks. A write is followed by a select and a wait for bit 3 to rise, up to 32768
    reads. The commands are the chip's own (the cartridge's EEPROM, entry 22), and the same code
    works both. The ROM keeps a few words there under a checksum and writes two of them at start-up;
    with the chip reading as nothing its writes ran out their whole wait, and a disc started about
    150 fields later than it does now. With a disc it is the frontend's save memory
    in place of the cartridge's EEPROM, whose lines reach no chip with the unit in the slot (the
    unit's ROM never uses them).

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
42. **A GameDrive's page register at F16014.** 34 ports in one aftermarket set unpack themselves
    into RAM and then test the cartridge. First they write 4004 and 1500 to C00000, write a long to
    800000 and read C00000; if the long is there, they skip the next test. If not, they read the
    long at 802000, write 12345 to F16014 (in Jerry's space) and read 802000 again: if it reads as
    before, they go back to their start and unpack again, so they never get past it; if it has
    changed, they write 543210 to F16014 and go on. The manual gives F16000-F16FFF to one of
    Jerry's six general purpose decodes, GPIO2, and names it "Cartridge": a strobe out to the
    cartridge connector when that space is touched. The cartridge is RetroHQ's Jaguar GameDrive,
    a flash cartridge holding 16 MB of memory. Its makers' programming notes (their homebrew API,
    public on GitHub as RetroHQ/JagGD) say that each of the six 1 MB pages from 800000 to DFFFFF
    shows one of the 16 1 MB banks of that memory, set for all six at once by a long with one
    nibble a page, page 0 lowest; their own routines go through the drive's BIOS, not this
    address, and the same notes put the drive's other registers in the same space (F16002,
    F16004). So 12345 puts bank 5 at 800000 and 543210 puts every page back as it was. That is
    what is made: a long at F16014 (its two words as they are written) moves the pages, and the
    cartridge is read through a copy with them moved. Not known, and guessed: what the banks past
    the end of the image hold (FF here: the image is not mirrored there as a cartridge's ROMs
    would be), whether the register starts as 543210 (it is set so at power) and what it reads
    as (it reads as nothing does, FFFF). The drive's memory card, files and writes are not made.
    RetroHQ's notes give how a program reaches them: a status register at F16002 and a data port
    at F16004 (a byte sent, the reply read at F16005), packets of a command word, a size and
    parameters, command 12 for the firmware's version and command 80 for the drive to send its BIOS,
    68000 code the program puts in its own RAM. The BIOS is a table of 26 calls (opening, reading,
    writing and seeking files and directories on the card, setting the pages, making the cartridge
    space writable) whose numbers and registers the notes give, but not what each does inside or what
    the drive answers. Making them would mean a BIOS of this core's own with that table behind
    command 80; no program here uses the card, so it isn't made.
43. **A program that looks for a Skunkboard.** One demo writes the Skunkboard's commands to
    C00000 and reads that address back, taking FF in its high byte as the answer it wants. On a
    one-megabyte cartridge, C00000 is the cartridge's first word again (entry 29). The whole image
    has the boot ROM's check data there and the demo shows nothing; the image without its first
    2000 bytes has FFFF there and the demo runs. What a flash cartridge without a Skunkboard
    answers at C00000 is not known.
44. **The CD unit's save cartridge** (Atari's Memory Track), made from Atari's documents
    (`src/savecart.c`, the CD Save Cartridge option, on). The SDK's "NV-RAM Cartridge Access Library"
    gives what a disc sees: the cookie '_NVM' at 2400 and a dispatcher at 2404, called with JSR, an
    opcode word and its parameters on the stack, the answer in d0; eleven calls (initialize, create,
    open, close, delete, read, write, search first and next, seek, inquire) and seven errors. The
    library's header (nvm.h, published with the cartridge's source) gives the flash's layout: 128
    KB in 512-byte blocks, block 0 the allocation table (a byte a block; bytes 0 to 3 a checksum, a
    version and the count of blocks used), blocks 1 to 7 the directory (199 entries of 18 bytes:
    first block, blocks, the program's name and the file's, packed three characters a word from 40),
    the rest data. The flash holds every byte inverted (the cartridge's BIOS source reads it so), so
    the save file holds it that way and an erased one is empty. The cartridge's own ROM isn't used.
    The unit's ROM puts 12345678 at 2400, reads the slot's header and has a sound processor program
    of its own check the header's signed block before it calls the cartridge (the same check the
    console's boot ROM makes); a header that passes is Atari's, so the slot reads as empty and what
    the cartridge leaves in RAM (the cookie, and a dispatcher of this core's own whose write to the
    cartridge space carries out the call) is put there when the ROM reads the header's flags. The
    calls follow the document where the library's C source differs: its seek never moves the
    position, and a stray semicolon makes a search of the program's own files find every file.
    Atari's notes say a file's size is rounded to 256 bytes; the source rounds to blocks of 512,
    which is what is made, and it keeps one block back (a file that would fill the cartridge is
    refused). Every call answers at once; on the cartridge a write erases and rewrites 16 KB of
    flash. The cartridge's manager (Option held as it starts) is not made. Of the 28 discs, the ones
    that told the player it was missing find it now, and two make and write files on their first
    run; `tests/savecart.c` checks the calls against the document.

## The controller ports

Atari's hardware release notes describe the ports, the standard controller's matrix, the 4-player
adaptor (the Team Tap) and the controllers that never reached the shops; the manual has the
registers. What the code does with them:

45. **The select lines.** A port's four lines drive only while JOYSTICK bit 15 is set (the manual
    and the notes); with it clear they are pulled up and select nothing (`joyRead`, `src/jerry.c`).
    The code had taken the low byte whatever bit 15 was; over 1,500 frames of each of the 93
    cartridges with a button held, nothing changed.
46. **The Team Tap.** The notes' table of the 16 codes: a single zero is socket 0's row, as for a
    controller plugged straight in, and the other twelve are sockets 1 to 3's rows, each socket's
    controller seeing its own code as socket 0's. The adaptor shows itself by B0 (B2 on the second
    port) reading 0 on socket 3's row 1, its C1 bit (`portRows`, `src/jerry.c`). What a program
    does: a cartridge in the sets that takes a Team Tap writes 815A (socket 3, row 1, on both
    ports) once and reads JOYBUTS; with an adaptor in the port its manual names, its main menu
    changes, and a button pressed on sockets 0, 1 and 2 brings in players 2, 3 and 4, as the
    manual lists them, while socket 3 brings in no one. The notes don't say what an empty socket
    reads; the code reads it as a controller with nothing pressed.
47. **The rotary controller.** The notes: it answers socket 1's codes (a controller plugged
    through it answers socket 0's), with its C3 bit 0 and its two phases on J10 and J11 of row 0,
    going 00, 01, 11, 10 when turned clockwise. The code moves the phases one quarter cycle each
    time row 0 is read, toward where the player has turned the wheel, so that a program sees every
    step however seldom it reads; how fast a real wheel can be turned against how often programs
    read it is not known. No program in the sets was seen reading a rotary controller, so none of
    this has been run against one. The other rows' data bits, which the notes leave blank, read as
    1. The controller plugged through it is given every other code.
48. **Not made:** the bank-switching controllers (the analogue joystick, the driving controller,
    the 6D controller and the head tracker, whose banks the notes give), the keyboard and mouse
    (the notes call its specification preliminary), and the light gun (the manual and the notes:
    LP on port 1's pin 6 latches LPH and LPV). Nothing in the sets uses them.

## Running in Fast

49. **Fast's turns after the 68000 writes to a RISC processor.** Fast lets each part run 512 ticks
    before the others catch up. One cartridge's 68000 builds a command block on its stack, puts the
    block's address in a mailbox in the graphics processor's RAM, and goes on; the graphics
    processor reads the block when its turn comes. With 512-tick turns the 68000 had returned and
    used that stack again first, so the graphics processor read a changed block, loaded the wrong
    code and stopped a minute in. So in Fast a write by the 68000 to either RISC processor's space
    ends the 68000's turn there and then (when one of the stretches below isn't running already),
    and turns are 64 ticks for the next 4,096 (`cpuWrite`, `src/cpu.c`; `jagRunFrame`, `src/jag.c`).
    That cartridge now runs on through its demo; Balanced gives every cartridge the same pictures
    and sound as before, and Fast the same pictures where it had them. It costs Fast up to about 6%
    on some cartridges. The stretch's length is a choice: long enough for that cartridge, nothing
    measured says what is enough for every program.

## The serial port and the link cable

The manual describes the asynchronous serial port's registers, its character format and its
interrupts; nothing here describes the JagLink cable that joins two consoles' ports. What the code
does (`src/jerry.c`, from `charTime` to `uartStatus`):

50. **Timing and buffers.** A character takes 11 bit times (start bit, eight bits, parity bit, stop
    bit; with parity off the ODD bit goes in the parity bit's place), each 16 ticks of the clock
    ASICLK makes. TBE is the holding register being empty: a character written while none is going
    out goes straight to the shift register, so TBE stays set. The receiver is "double buffered"
    (the manual: a second character can be received before the first is read): a character that
    comes in while the last is unread waits in the shift register and moves up a bit time after the
    last is read, and one that comes behind that is lost, with OE set. The manual says only that an
    overrun is a character received before the last was read; which of the two is lost is a choice.
    Without the second place, one two-player game over the cable lost a character of a quick burst
    and reported a network error; without any limit, another, whose consoles send a greeting over and
    over until the other answers, got a backlog of stale greetings and did the same. Bit 6 of
    ASICTRL clears the errors whenever it is written as 1. A break (TXBRK set) arrives as a zero
    without its stop bit, so with a framing error. The netlist (the MiSTer core's translation of
    UART2.NET) does otherwise, and is not followed yet: when a character's stop bit is in it goes to
    the receive register whatever is there, setting OE if the last was unread, so the older one is
    lost; and with any error set the receiver starts no new character until the errors are cleared.
    That leaves one character's time to read each, not two; it wants a linked test with the game
    above before it is taken. Atari's SDK adds two warnings, neither made: clearing the errors locks
    the UART if its input is active then (`jaguar.inc`, U_MCLRERR), and a start bit seen at a
    certain phase of the divide-by-16 clock is shifted in twice, the byte arriving shifted left (the
    hardware bug list; programs send a dummy byte with its top bit set before each packet).
51. **Interrupts.** The manual lists the receiver's (a character, a parity, framing or overrun
    error) and the transmitter's (the buffer empty) without saying whether they are levels or
    edges. They are taken as one level, TINTEN and TBE or RINTEN and a character or error waiting,
    whose rising edge Jerry latches as it does its other sources. In the netlist each is an edge of
    its own (a character, each error, TBE), ORed: a new error while a character waits interrupts
    again, as does setting RINTEN while one waits.
52. **The cable.** While two consoles are linked, each runs in slices of a quarter of a 60th of a
    second (`JAG_LINK_SLICE`), and between slices the characters each sent in its last slice go to
    the other. A character arrives a number of slices after the point where it finished going out,
    two (8 ms) unless set otherwise, and no sooner than one character time after the last; a cable
    takes no time at all. Two two-player games played on at every delay tried, from one slice to
    eight, in Fast and in Balanced. Over a frontend's netplay the Link Delay option sets the slices,
    from 4 to 50 ms; after five seconds with nothing from the other console, the two stop keeping
    step and each takes the other's characters as they come. The output and input polarity bits are kept but don't change what arrives,
    since both consoles run the same program. SERIN (ASISTAT bit 13) reads 0 as before; what the pin
    reads with no cable is not known.

## The 68000 under interrupt

53. **Its bus priority.** The manual's list of bus masters has "CPU under interrupt" above the
    graphics processor's and the blitter's normal priorities, and INT2: when an interrupt is
    applied to the 68000 their priorities drop so that it can answer promptly, until INT2 is
    written, after which it runs nothing until the next interrupt or the end of the blit. Here a
    source latching in INT1 (or the line rising when one waiting is enabled) raises the 68000, and
    a write to INT2 lowers it unless an interrupt is still applied then. While raised, a blit at
    normal priority doesn't stop it; one with BUSHI set (the blitter's higher priority, above the
    68000 under interrupt) does. A blit that is holding it off when an interrupt comes lets it go on
    from that moment, and the time the blit still had is what it waits at INT2, as is a blit it
    went on past; an interrupt during that wait ends it. Which event the manual's "an interrupt is
    applied" is (a source latching, the line, or the 68000 taking it), whether the blitter is
    slowed by the 68000's own cycles while below it, and what the graphics processor loses are not
    known; the graphics processor isn't held off by the 68000 here at all. The netlist answers two
    of these. Its arbiter (ARB.NET) has the manual's order, and the request for "CPU under
    interrupt" is the handler flag itself, not the 68000 asking for a cycle: the flag is set while
    Tom's interrupt output is active (a source latched and enabled) and cleared by a write to INT2
    only if none is still latched (MISC.NET). So for the whole of the routine the graphics
    processor at its normal priority and a blit at normal priority get no bus cycles at all, while
    the DSP, above it, is not held. Holding the graphics processor needs it to stop mid-program at
    its next access outside its RAM until the 68000 writes INT2, which nothing here does yet; it is
    not made. Before this, one
    two-player game lost characters over the link: its receiving 68000 read the first of four in
    its interrupt routine, was then held 1.5 ms by a blit the graphics processor started, and the
    second came in before the routine cleared Jerry's latch, so it went unanswered and the fourth
    was lost. Each step short of the whole rule above (raising on the line's edge only, lowering
    at INT2 whatever is applied) still lost a character at some delay; with all of it, every
    character in two and a half minutes of linked play at delays of two to four slices is read
    within a quarter of a millisecond.

## Shading and Z in the blitter

54. **The intensity and Z registers, and saturation.** The manual names F0227C to F02288 Intensity 0
    to 3 and F0228C to F02298 Z0 to Z3, and says only that each sets "the corresponding" part of the
    computed intensity or Z registers. Here Intensity 0 and Z0 set the low sixteen bits, the part a
    blit a pixel at a time uses (open question 4), and Intensity 3 and Z3 the high sixteen bits, the
    first pixel of a phrase. The programs say so: one that shades a phrase at a time writes its four
    values so that only this order gives a smooth slope, in both intensity and Z (hundreds of
    blits, none the other way), and three that shade a pixel at a time write Intensity 0 or Z0
    alone, with the colour in the low word of the pattern data. The other order, which the code had,
    drew the first program's surfaces in stripes four pixels wide, shaded the others' pixels from a
    value they never set, and left one game's sky black and its ground in streaks. Both intensity
    and Z saturate (the manual: "clipped there, rather than wrapping round"): an intensity at 0 or
    FF.FFFF, a Z at 0 or FFFF.FFFF, both fractions included, which the manual doesn't say. The
    intensity increment is the low 24 bits of its register, signed, and its top byte adds to the
    colour (the manual); with TOPBEN set the intensity's carry goes on into the colour and it does
    not saturate. Neither the fraction at the ends nor TOPBEN's case was seen in a program here
    (`stepLanes`, `setLane`, `src/blitter.c`).

## The bus, timed on a console

55. **The RAM's refresh.** One refresh is owed every 64 ticks times one more than MEMCON2's bits 8
    to 11 (none at 0), up to eight. Those owed are done together when the object processor reaches a
    stop object, or at the start of a line when eight are owed; each takes 8, 7, 6 or 4 ticks by the
    DRAM speed, above every other master on the bus, and leaves no row open (the netlist notes,
    MISC.NET; `refreshes` in `src/tom.c`). With the video off no stop object is reached, so they are
    done eight at a time. The console's probes (56) don't time it apart from the rest.
56. **The console's bus probes.** `tools/hwtime.c` makes each probe a console ran into a cartridge
    of its own and times it as the console's program did, by VC's count of half lines, beside the
    console's figure. The 68000's loops of registers, RAM reads and RAM writes, from ROM and from
    RAM, all take 3.4% to 3.9% longer on the console, the difference its own vertical blank routine
    makes (28); its sums of ROM at each of MEMCON1's speeds 1.5% longer. A RISC loop of four
    instructions in the chip's RAM keeps the same pace as the console's (11). A loop of RAM loads
    beside the 68000's: the graphics processor's turns within 2% of the console's, the DSP's within
    5%, and the 68000's time beside them within 1% and 2% once its own difference is taken off.
    Blits (7): within 4% for 320x100 and 64x64, after each side's time for an empty blit. Not
    matched: the 68000's time with a 320x200 8-bit bitmap shown (19), the two RISC processors' loops
    of RAM loads run together (11), blits of lines a phrase wide (7), and the empty blit, which here
    takes a fifth of the console's time: there it is mostly the probe program's own C code, so the
    probes can't tell how much of it the blitter takes.

    The second program (github.com/slaapliedje/jaguar-hw-probe, GPL; the console's EEPROM save is in
    its results) is built with the Jaguar SDK's own compiler and runs here unchanged, its results
    read from the EEPROM by its own decoder. It times with Jerry's timer (two ticks a count), under
    five loads in turn: no bitmap, one, two and three 320x200 8-bit bitmaps, and the blitter
    filling. In Exact, against the console: the 68000's loops a frame with none, one and two bitmaps
    3446, 3154 and 2875 against 3389, 3090 and 2786; the DSP's eight reads of RAM in an interrupt
    77, 84 and 89 counts against 70, 76 and 82 (11); a 320x100 fill 6740 against 6565, a copy 24626
    against 26424 (7% short); the frame and the sound interrupts' rate the same. The sound
    interrupt's spacing, which the DSP times by reading Jerry's timer, spreads on the console by 12%
    with one bitmap and 23% with two, by the object processor's time on the line: the DSP's reads of
    Jerry's registers wait for it as its reads of RAM do. Here it spread by 2% until they did, and
    now by 10% and 20%. Not matched: three bitmaps (19).

## The video's colour modes

57. **Variable mode with the mode RGB16 (beyond the manual; the netlist agrees).** The manual:
    with VMODE's VARMOD set, bit 0 of each line buffer word chooses its coding; set, bits 1 to 5
    are green, 6 to 10 blue and 11 to 15 red; clear, the word "is treated as a CRY pixel", which it gives as the way to put
    an RGB window on a CRY background. It says nothing of VARMOD with MODE other than CRY. A retail
    platform game (all three of its versions here) and a homebrew shooter's demo set VARMOD with
    MODE at RGB16, and their palettes are plain 16-bit RGB: ramps of colour in which bit 0 is
    green's lowest bit, set in one colour and clear in the next. Read as CRY where the bit is clear,
    every second colour of a ramp is far off, and title screens, menus and backgrounds come out
    striped and speckled; the games plainly expect RGB throughout. The code reads a word with bit 0
    clear as MODE says, CRY or RGB16, and one with it set as RGB with green in bits 1 to 5
    (`convertLine` and `colourAt`, `src/tom.c`). With MODE at CRY that is the manual's rule, and of
    the 93 cartridges here only those four change. The netlist does the same: a word is converted
    as RGB if MODE is RGB16, whatever bit 0 is, or if VARMOD is set and bit 0 is 1, and with VARMOD
    set bit 0 is made 0 first (PIX.NET), so green's lowest bit is lost either way.
