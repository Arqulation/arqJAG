/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_JAG_H
#define ARQ_JAG_H

#include "common.h"
// The 68000's registers for address errors, which cpufault.c takes (the Address Errors option).
#define M68K_FAULTS
#include "m68k.h"
#include "risc.h"

// The Atari Jaguar: a 68000, Tom (the GPU, the object processor, the blitter, video) and Jerry (the DSP,
// timers, sound, the controllers), with a cartridge, and the Jaguar CD's Butch and its drive. All of it
// is one struct, saved and loaded as it stands; what a state doesn't hold (the cartridge, the BIOS, the
// disc, the picture and sound made so far) is beside it.
//
// Time is counted in ticks of the system clock (26.590906 MHz on an NTSC console): the two RISC
// processors, the blitter and the object processor run on it, the 68000 on half of it.

#define ARQ_JAG_VERSION "1.6"

enum { JAG_CLOCK_NTSC = 26590906, JAG_CLOCK_PAL = 26593900 };
enum { JAG_RAM_SIZE = 0x200000, JAG_ROM_MAX = 0x600000, JAG_BIOS_SIZE = 0x20000 };
// The picture: up to this many pixels across (a pixel one clock tick wide) and lines down.
enum { JAG_VIDEO_WIDTH = 1440, JAG_VIDEO_HEIGHT = 320, JAG_LBUF = 720 };
enum { JAG_AUDIO_RATE = 48000, JAG_AUDIO_MAX = 2048 };
// Who is on the bus.
enum { WHO_M68K, WHO_GPU, WHO_DSP, WHO_OP, WHO_BLIT };
// What comes round by the clock: Tom's half lines and its timer, Jerry's two timers and its serial
// words, the CD drive's sectors, and within a line the object processor's start and the video interrupt.
enum { EV_HALFLINE, EV_TOM_PIT, EV_JPIT1, EV_JPIT2, EV_I2S, EV_CD, EV_BLIT, EV_UART_TX, EV_UART_RX, EV_OP_START, EV_VI, EV_CD_ANSWER, EV_COUNT };
#define JAG_NEVER UINT64_MAX

// A controller's buttons, as bits of jagPads.
enum {
	PAD_UP = 1 << 0, PAD_DOWN = 1 << 1, PAD_LEFT = 1 << 2, PAD_RIGHT = 1 << 3,
	PAD_A = 1 << 4, PAD_B = 1 << 5, PAD_C = 1 << 6, PAD_PAUSE = 1 << 7, PAD_OPTION = 1 << 8,
	PAD_0 = 1 << 9, PAD_1 = 1 << 10, PAD_2 = 1 << 11, PAD_3 = 1 << 12, PAD_4 = 1 << 13, PAD_5 = 1 << 14,
	PAD_6 = 1 << 15, PAD_7 = 1 << 16, PAD_8 = 1 << 17, PAD_9 = 1 << 18, PAD_STAR = 1 << 19, PAD_HASH = 1 << 20,
};

// Tom's registers from F00000, as words (the index is the address's low byte halved).
enum {
	T_MEMCON1 = 0x00 / 2, T_MEMCON2 = 0x02 / 2, T_HC = 0x04 / 2, T_VC = 0x06 / 2, T_LPH = 0x08 / 2, T_LPV = 0x0a / 2,
	T_OB0 = 0x10 / 2, T_OLP = 0x20 / 2, T_OBF = 0x26 / 2, T_VMODE = 0x28 / 2, T_BORD1 = 0x2a / 2, T_BORD2 = 0x2c / 2,
	T_HP = 0x2e / 2, T_HBB = 0x30 / 2, T_HBE = 0x32 / 2, T_HS = 0x34 / 2, T_HVS = 0x36 / 2, T_HDB1 = 0x38 / 2,
	T_HDB2 = 0x3a / 2, T_HDE = 0x3c / 2, T_VP = 0x3e / 2, T_VBB = 0x40 / 2, T_VBE = 0x42 / 2, T_VS = 0x44 / 2,
	T_VDB = 0x46 / 2, T_VDE = 0x48 / 2, T_VEB = 0x4a / 2, T_VEE = 0x4c / 2, T_VI = 0x4e / 2, T_PIT0 = 0x50 / 2,
	T_PIT1 = 0x52 / 2, T_HEQ = 0x54 / 2, T_BG = 0x58 / 2, T_INT1 = 0xe0 / 2, T_INT2 = 0xe2 / 2,
};
// The 68000's interrupts, as Tom's INT1 numbers them, and the GPU's and the DSP's.
enum { INT_VIDEO, INT_GPU, INT_OBJECT, INT_TIMER, INT_JERRY };
enum { GPU_INT_CPU, GPU_INT_JERRY, GPU_INT_TIMER, GPU_INT_OBJECT, GPU_INT_BLITTER };
enum { DSP_INT_CPU, DSP_INT_I2S, DSP_INT_TIMER1, DSP_INT_TIMER2, DSP_INT_EXT0, DSP_INT_EXT1 };
// Jerry's interrupts to the 68000 (JINTCTRL's bits).
enum { JINT_EXT, JINT_DSP, JINT_TIMER1, JINT_TIMER2, JINT_ASYNC, JINT_SYNC };

struct Tom {
	u16 reg[0x80];            // F00000 to F000FF, as written
	u16 vc;                   // the half line counter, 0 to VP
	u16 field;                // which field (VC's bit 11)
	u16 intEnable, intPending;
	u16 clut[256];
	u16 lbuf[2][JAG_LBUF];    // the two line buffers: one written while the other is shown
	u32 writing;              // which the object processor writes this line
	u64 lineStart;            // when the half line began
	u64 ob;                   // the object the object processor last latched
	u32 olp;
	// The object processor, part way down its list: stopped at a GPU object until the flag register is
	// written, or done for the line.
	u32 opAt;
	u8 opWaiting, opActive;
	u8 opOff;                 // started without the boot ROM: no list until the program gives one
	u8 lineOpen, lineActive;  // a line is being made; it is one of the display's
	u16 opVc;                 // the line it is doing
	// The picture being made: where it starts and how big it is, fixed as each field starts.
	u16 top, left, width, height, pixelWidth;
	u16 finest;               // the narrowest pixel a line of the field in progress had (0: none yet)
	u32 frames;
	// The bus the object processor took on the line under way (ticks, from opStart), which the
	// processors below it wait out (tomBusWait).
	u64 opStart;
	u32 opBus;
	u32 refOwed;  // the RAM's refresh: ticks since the last were done (refreshes)
	u8 vLatch;    // a display line (tomHalfLine)
};

struct Blitter {
	u32 reg[0x28];            // F02200 to F0229F, as longs
	u64 srcd, dstd, dstz, srcz1, srcz2, patd;
	u64 busyUntil;            // when the blit under way is over: its work is done at its start, and it stays busy this long
	u64 busyFrom;             // when it began (after the one before it, if that was still going)
};

struct Eeprom {
	u8 data[2048];            // its words, high byte first: 64 of them (a 93C46) unless more are asked for
	u16 words;                // 64, 256 or 1024
	u8 addressBits;           // 6, 8 or 10
	u8 guessed;               // the size is a guess, which the length of the program's first unlock settles
	u8 state, count;          // where in a command it is, and bits still to come (or clocks after an unlock)
	u32 shift;                // bits clocked in, or going out
	u16 address;
	u8 command, writable, in, out, dirty, selected;
};

// A character on the serial link: when it finished arriving (clock ticks from the start of a slice, or
// the time itself in the receiver's queue), its eight bits, the parity bit as bit 8, and bit 9 for a
// break.
enum { LINK_PARITY = 0x100, LINK_BREAK = 0x200, JAG_LINK_MAX = 512 };
struct JagLinkChar {
	u64 at;
	u16 bits;
};

// The asynchronous serial port (ASI): a character goes out from a holding register through a shift
// register, and one comes in to a data register.
struct Uart {
	u16 ctrl, clk;            // ASICTRL as written, ASICLK
	u16 errors;               // ASISTAT's PE, FE and OE
	u8 data, full;            // the last character in, and whether it is still to be read
	u8 waiting;               // a character behind it, come in but waiting in the shift register
	u16 waitingBits;
	u8 hold, holding;         // a character waiting to go out
	u16 sending;              // the one going out, as it will arrive
	u8 busy, line;            // whether one is going out; the interrupt it asks for
	u64 sliceStart;           // when the link's slice began
	u64 lastAt;               // when the last character from the other console arrives
	u16 queueAt, queueCount;  // characters from the other console not yet arrived (jag.linkQueue)
};

struct Jerry {
	u16 pit[4];               // JPIT1 to 4: timer 1's prescaler and divider, then timer 2's
	u16 clk[3];
	u16 intEnable, intPending;
	struct Uart uart;
	u16 joyOut;               // F14000 as written: the rows selected, sound on, outputs on
	u32 sclk, smode;
	u16 rxLeft, rxRight;      // what the serial port last took in (from the CD unit)
	i16 dacLeft, dacRight;    // what the converters are playing
	u8 ws;                    // the word strobe
	u64 wsAt;                 // when it last turned over, while that isn't an event (jerry.c)
	u8 line;                  // its interrupt output to Tom
	u64 timerStart[2];        // when each timer was last loaded
	// Sound made from the converters' output: the time it is made up to, where in an output sample that
	// is, and the sample's sum so far.
	u64 audioAt;
	u32 audioPhase, audioTicks;
	i64 audioSum[2];
	struct Eeprom eeprom;
	// A rotary controller's wheel on each port: where the program last saw its two phases, and where
	// the player has turned it to, in quarter cycles of the phases.
	i32 rotaryAt[2], rotaryTo[2];
};

// The Jaguar CD's controller, Butch, and the drive behind it.
struct Butch {
	u8 present;               // a CD unit is attached
	u8 slot;                  // the cartridge space shows the unit's own slot, not its ROM
	u32 ctrl;                 // BUTCH: interrupt enables (low byte) and what is waiting (9 to 14)
	u32 dscntrl, i2cntrl, sbcntrl, subdata, subdatb, sbTime;
	u16 response[512];        // the drive's answers not yet read (a long table of contents is five a track)
	u16 responseAt, responseCount;
	u16 responseComing;       // how many more are on their way from the drive (EV_CD_ANSWER), kept after those
	u8 command[4];            // a seek's minute and second, kept until its frame comes
	u8 mode;                  // the drive's mode: 1 single speed or 2 double in its low bits, bit 3 CD-ROM data
	u8 playing, paused, session, error;
	u8 lidOpen;               // the frontend has the lid open (cdLid)
	i32 lba;                  // the sector under the head
	u8 sector[2352];          // the sector being sent
	u32 sectorAt;             // bytes of it already sent
	u16 right;                // the sample's right word, which follows its left by half a sample
	u8 word;                  // which word is next: 0 left, 1 right
	u16 fifo[32];
	u8 fifoAt, fifoCount;
	u8 tocAt, tocEnd, tocSession;  // a long table of contents being answered
	// The unit's save memory, a 93C46 at BUTCH + 2C: what was last written there (bit 0 its chip
	// select, low for selected; bit 1 its clock; bit 2 its data in) and the chip (cd.c).
	u8 eeLines;
	// The save cartridge in the unit's slot (savecart.c): whether its routines have been told the
	// program's name, which they keep packed, the program's open files (each its first block, 0 for a
	// handle not in use, and where in it the next byte is), and where a search of its directory is.
	// dirty is set by any write to the flash, for the frontend's copy.
	struct {
		u8 ready, searchOwn, dirty;
		u16 searchAt;
		u16 app[5];
		struct {
			u8 start;
			u32 offset;
		} file[3];
	} saveCart;
	struct Eeprom eeprom;
};

// How long the 68000 and the RISC processors run apart. In Fast, after the 68000 writes to either
// RISC processor, turns are Balanced's length for a stretch: a program may put the parameters of an
// order on the 68000's stack, post where they are and go on, reusing that stack, before the processor
// has read them (one cartridge's graphics processor then loads its code from the wrong place;
// docs/OPEN-QUESTIONS.md, 49).
enum { FINE_QUANTUM = 64, FINE_STRETCH = 4096 };

enum { JAG_CPU_LOG = 256, JAG_RISC_LOG = 64 };

struct Jaguar {
	u64 now;                  // the time every part has reached
	u64 event[EV_COUNT];      // when each next comes
	u64 nextEvent;
	u32 clockRate;
	u8 pal, mode, frameDone, hleBoot;
	// Fast: the 68000 has written to a RISC processor's registers or RAM, so its turn ends there; and
	// turns are as short as Balanced's until fineUntil, so that processor answers before the 68000
	// has run far past what it posted.
	u8 cpuYield;
	u64 fineUntil;
	// The row (page) of the RAM left open by the last access that charged for opening one (jagRamTurn).
	u32 dramRow;
	struct {
		struct M68000 m68k;
		u64 clock;
		u8 irq;               // Tom is asking for its interrupt
		// Under interrupt: from Tom asking until INT2 is written, the 68000 is above the blitter on the
		// bus (unless a blit asks for its high priority), and owed is when the last blit it went on past
		// ends; it waits for that at the write to INT2.
		u8 raised;
		// In a state only (jagStateSave): how far back in the bus's logs each RISC processor's last looks
		// ended. The 68000's times don't always go up, so where a look starts can matter.
		u16 cpuBusBack[2];
		u8 riscBusBack[2];
		u64 owed;
		// Held: a blit at normal priority (or the wait at INT2) is holding it off and it has begun nothing
		// since; blitFrom is where it was held from, and an interrupt lets it go on from there.
		u64 blitFrom;
		u8 held;
		// Its bus cycles, the last JAG_CPU_LOG of busCount: where each began and ended, for another
		// master wanting the bus at a time the 68000 may have had it (jagCpuBus), and whether each was to
		// the cartridge. row: the RAM's row its own accesses left open.
		u64 busFrom[JAG_CPU_LOG], busTo[JAG_CPU_LOG];
		u64 busCount;
		u8 busRom[JAG_CPU_LOG];
		u32 row;
	} cpu;
	struct Risc gpu, dsp;
	struct Tom tom;
	struct Blitter blit;
	struct Jerry jerry;
	struct Butch cd;
	// Each RISC processor's times on the bus outside its RAM, the last JAG_RISC_LOG of riscBusCount:
	// from its turn to ask for the bus to the end of its access (jagRiscBus).
	u64 riscBusFrom[2][JAG_RISC_LOG], riscBusTo[2][JAG_RISC_LOG];
	u32 riscBusCount[2];
	// A Jaguar GameDrive's page register (F16014, a long): which of the cartridge's 1 MB banks each
	// of the six 1 MB pages from 800000 shows, one nibble each, page 0 lowest; at power every page
	// shows its own bank (543210).
	u32 cartPages;
	u32 gpuRam[0x1000 / 4];   // the RISC processors' RAM, as longs in the host's byte order
	u32 dspRam[0x2000 / 4];
	u8 ram[JAG_RAM_SIZE];     // as the 68000 sees it: big-endian
	// The serial port's characters from the other console not yet arrived, in order. Last, out of
	// the way: inside Jerry it put the parts used most further apart and slowed the machine down.
	struct JagLinkChar linkQueue[JAG_LINK_MAX];
	// The CD unit's save cartridge's flash memory as the chip holds it, every byte inverted
	// (savecart.c), past everything used often.
	u8 saveCartFlash[0x20000];
};

extern struct Jaguar jag;
// The cartridge (jagRomSize 0: none), the boot ROM (NULL: the core starts the cartridge itself), and
// the DSP's wave table ROM as longs.
extern u8* jagRom;
extern u32 jagRomSize;
extern u32 jagRomMask;  // the address lines a cartridge decodes (jagRead16)
extern const u8* jagBios;
extern i32 jagWaveRom[1024];
// Makes jagRom show the pages jag.cartPages asks for (after it changes, a power-on or a state load).
void jagCartPages(void);
// The picture: jagVideo holds JAG_VIDEO_WIDTH * JAG_VIDEO_HEIGHT pixels (0x00RRGGBB), of which the first
// jagVideoWidth by jagVideoHeight are the last field's; jagVideoPixel is how many clock ticks wide a
// pixel is.
extern u32* jagVideo;
extern u32 jagVideoWidth, jagVideoHeight, jagVideoPixel;
// The picture at twice the resolution, drawn beside the console's when jagHiRes is on: jagVideoHi holds
// JAG_HI_WIDTH * JAG_HI_HEIGHT pixels, of which the first 2 * jagVideoWidth by 2 * jagVideoHeight are
// the last field's. It changes only what is shown: nothing of it is in the console or its states, and
// it can be turned on and off at any time (jagSetHiRes).
enum { JAG_HI_WIDTH = 2 * JAG_VIDEO_WIDTH, JAG_HI_HEIGHT = 2 * JAG_VIDEO_HEIGHT };
extern u32* jagVideoHi;
extern bool jagHiRes;
void jagSetHiRes(bool on);
// How the 2x picture's recorded pixels are sampled (jagSetHiSampling): as the object processor draws
// each line (JAG_HI_NOW, tom.c's hiQuarters), or once the picture is done (JAG_HI_LATER: jagHiQuarters
// and jagHiApply, which a frontend may share out among threads). Done later, the object processor draws the console's pixel in all four quarters,
// as for a pixel without a record, and notes a job; when the picture's last line has been shown the
// quarters are worked out as hiQuarters would, from the record, the RAM and the cartridge as they are
// then, and put in the picture where the console's pixel is still shown. A recorded pixel of an object
// that is added to what is under it (RMW) is left as it is. It can be changed at any time; it matters
// only with the 2x picture.
enum { JAG_HI_NOW, JAG_HI_LATER };
extern u8 jagHiSampling;
void jagSetHiSampling(u32 how);
// With JAG_HI_LATER: the field's jobs' quarters, the part-th of parts of them, then the lines with jobs,
// with their quarters, into the 2x picture, the part-th of parts of them. All the parts of the first
// must be done before the second begins; the parts of each may be done at once on different threads.
void jagHiQuarters(u32 part, u32 parts);
void jagHiApply(u32 part, u32 parts);
// The field's jobs (tom.c):
// - A job is JAG_HI_JOB words: the pixel's address (bits 0-23), 16-bit pixels (24), its place in its
//   phrase (25-27), whether the object is transparent (28) and how many of the object's lines are under
//   its line, up to 2 (29-30); its phrase's address (0-23) and the
//   object's pitch (24-26); how far apart the object's lines are; its value (0-15), the object's
//   palette base (16-23) and the colour table it was drawn with (24-31, an index into cluts).
// - A line is JAG_HI_LINE words, for a line of the picture with jobs: its row of the console's picture,
//   its first job, and the from, to, at, step, limit and vmode convertLineHi was given for it. Its map is
//   JAG_HI_MAP halfwords, its two rows of the 2x line buffer one after the other: 0 where no job's
//   quarter was drawn last, else (the job from the line's first, plus 1) << 2 | the quarter.
// - The colour tables are JAG_CLUT entries each.
enum { JAG_HI_JOB = 4, JAG_HI_LINE = 8, JAG_HI_MAP = 2 * 2 * JAG_LBUF, JAG_HI_JOBS = 1 << 18, JAG_HI_LINE_JOBS = 1 << 14, JAG_HI_CLUTS = 256,
	JAG_CLUT = 256 };
// The field's sound: jagAudioCount stereo pairs at JAG_AUDIO_RATE.
extern i16 jagAudio[JAG_AUDIO_MAX * 2];
extern u32 jagAudioCount;
// What is plugged into each controller port: a controller, a Team Tap with a controller in each of
// its four sockets, or a rotary controller with a controller plugged through it.
enum { JAG_PORT_PAD, JAG_PORT_TEAMTAP, JAG_PORT_ROTARY };
extern u8 jagPort[2];
// The controllers' buttons: jagPads[port * 4 + socket], socket 0 a controller plugged straight in.
extern u32 jagPads[8];
// How far each port's rotary controller is turned this frame, in quarter cycles, clockwise positive.
extern i32 jagRotaryTurn[2];
// The serial port's other end, another console (a JagLink cable). While jagLinked, a frame stops
// every JAG_LINK_SLICE clock ticks (a quarter of a frame at 60 a second) to call jagLinkTick: then
// jagLinkSent holds each character this console finished sending in the slice just run (at: ticks
// from the slice's start), and the tick hands the other console's to jagLinkReceive, which arrive in
// the next slice at the same times.
enum { JAG_LINK_SLICE = JAG_CLOCK_NTSC / 240 };
extern bool jagLinked;
extern void (*jagLinkTick)(void);
extern struct JagLinkChar jagLinkSent[JAG_LINK_MAX];
extern u32 jagLinkSentCount;
void jagLinkReceive(const struct JagLinkChar* chars, u32 count);

// jag.c
void jagInit(void);
// Gives back what jagInit and jagLoad allocated; jagInit starts again.
void jagFree(void);
// A cartridge image, or a program for RAM (an .abs, .cof or JagServer file, or plain code for 0x4000);
// the data is copied. NULL: no cartridge (the CD unit's own).
bool jagLoad(const u8* data, size_t size);
void jagSetBios(const u8* bios);
// The cartridge EEPROM's size, by its address bits: 6 (128 bytes, a 93C46), 8 (512, a 93C66) or 10 (2K,
// a 93C86); 0 chooses by the program loaded. After jagLoad and before jagPower.
void jagSetEeprom(int bits);
// A CRC-32 of the first 10000 bytes of the program's code (the cartridge's from 2000), whatever form
// its file came in.
u32 jagProgramCrc(void);
void jagSetWaveRom(const u8* rom, size_t size);
void jagPower(bool pal, int mode);
void jagRunFrame(void);
size_t jagStateSize(void);
void jagStateSave(void* to);
bool jagStateLoad(const void* from, size_t size);
u8 jagRead8(u32 address, int who);
u16 jagRead16(u32 address, int who);
u32 jagRead32(u32 address, int who);
void jagWrite8(u32 address, u8 data, int who);
void jagWrite16(u32 address, u16 data, int who);
// The bits of mask only.
void jagWrite16m(u32 address, u16 data, u16 mask, int who);
void jagWrite32(u32 address, u32 data, int who);
void jagSchedule(int event, u64 when);
// The 68000 held off the bus for this many ticks.
void jagStall(u32 ticks);
// Another master (who: the graphics processor 0, the DSP 1) wanting the bus at when, which it last had
// until *since: the ticks it waits for the 68000's cycle under way, slow more if that was to the
// cartridge, and, when the 68000 has had the bus since, hand more for it to be handed over (romHand more
// from a cycle to the cartridge); the 68000, wanting it again in that time, is held up charge ticks.
// *since is set to when the master has it.
u32 jagCpuBus(int who, u64 when, u64* since, u32 hand, u32 romHand, u32 slow, u32 charge);
// A RISC processor (who) asking for the bus at when: the ticks it waits for the other's time on it. Each's
// times end in order, so none is waited for if the last ended by when.
u32 jagRiscBusWait(int who, u64 when);
static inline u32 jagRiscBus(int who, u64 when) {
	u32 const n = jag.riscBusCount[!who];
	return n && jag.riscBusTo[!who][(n - 1) % JAG_RISC_LOG] > when ? jagRiscBusWait(who, when) : 0;
}
// Its time on the bus, from its turn to ask for it until its access was done.
static inline void jagRiscHeld(int who, u64 from, u64 to) {
	u32 const i = jag.riscBusCount[who]++ % JAG_RISC_LOG;
	jag.riscBusFrom[who][i] = from;
	jag.riscBusTo[who][i] = to;
}
// The RAM's rows: a row is 2K, one open at a time; opening another costs 3, 5 or 7 ticks more than the
// two of a cycle on the open one, by the DRAM speed in MEMCON1's bits 5 and 6 (docs/OPEN-QUESTIONS.md, 7).
enum { JAG_DRAM_ROW_SHIFT = 11 };
static inline u32 jagDramRow(u32 a) {
	return (a & (JAG_RAM_SIZE - 1)) >> JAG_DRAM_ROW_SHIFT;
}
static inline u32 jagDramOpen(void) {
	static const u8 extra[4] = { 7, 7, 5, 3 };
	return extra[jag.tom.reg[T_MEMCON1] >> 5 & 3];
}
// The time a RISC processor's read or write of the RAM at when waits beyond the cycle it is charged:
// for the object processor's part of the line, and to open its row; and a blit under way at normal
// priority is made longer by it (jagRamTurn).
u32 jagRamTurn(u64 when, u32 a);
// The object processor's part of the bus: what an access at when waits for it, and a blit of ticks
// made longer by it.
u32 tomBusWait(u64 when);
// The same without the RAM's row: what an access to a register outside the chip waits.
u32 tomOpWait(u64 when);
u64 tomBusStretch(u64 ticks);
// The time the part on the bus has reached.
u64 jagTime(int who);

static inline u16 ramRead16(u32 a) {
	const u8* p = &jag.ram[a & (JAG_RAM_SIZE - 2)];
	return (u16) (p[0] << 8 | p[1]);
}

static inline u32 ramRead32(u32 a) {
	return (u32) ramRead16(a) << 16 | ramRead16(a + 2);
}

static inline u64 ramRead64(u32 a) {
	return (u64) ramRead32(a) << 32 | ramRead32(a + 4);
}

static inline void ramWrite16(u32 a, u16 v) {
	u8* p = &jag.ram[a & (JAG_RAM_SIZE - 2)];
	p[0] = (u8) (v >> 8);
	p[1] = (u8) v;
}

static inline void ramWrite32(u32 a, u32 v) {
	ramWrite16(a, (u16) (v >> 16));
	ramWrite16(a + 2, (u16) v);
}

// The 2x picture's record of the RAM, one entry for each byte a pixel of 8 or 16 bits can start at,
// NULL while the 2x picture is off. A pixel a blit wrote from a source A1 walked (a texture) keeps
// which source (tex, from 1; 0 none) and where A1 stood when it was read (16.16); tag is the pixel as
// written, so one written since by anything else is known by no longer matching it.
struct HiRec {
	u16 tag, tex;
	i32 u, v;
};
extern struct HiRec* hiRec;
// Each 4 KB of the RAM: whether a pixel in it has had a record since the record began.
enum { HI_PAGE_BITS = 12 };
extern u8 hiPages[JAG_RAM_SIZE >> HI_PAGE_BITS];
// The pages whose records are kept (hiKeepPage) before the next write to them, so that loading the state
// last saved or loaded puts them back.
extern u8 hiUnkept[JAG_RAM_SIZE >> HI_PAGE_BITS];
void hiKeepPage(u32 page);
static inline void hiRecKeep(u32 a) {
	if (UNLIKELY(hiUnkept[a >> HI_PAGE_BITS])) {
		hiKeepPage(a >> HI_PAGE_BITS);
	}
}
void hiClear(void);
// blitter.c: a pixel's other three quarters, q[1] to q[3], from its place (u, v) in source tex and the steps to its
// right (hu, hv) and lower (wu, wv) neighbours' places, half way along each step taken; q[0] is the
// pixel, and what a quarter is when its step isn't taken or its texel can't be had.
void blitHiQuarters(u32 tex, i32 u, i32 v, i32 hu, i32 hv, i32 wu, i32 wv, bool across, bool down, u32 q[4]);
// Whether two recorded sources are the same picture (drawn with different shading, say).
bool blitHiSameSource(u32 a, u32 b);
void blitHiForget(void);

// cpu.c
void cpuPower(void);
void cpuStart(u32 stack, u32 pc);
void cpuRun(u64 until);
void cpuLoaded(void);
// The 68000 that takes address errors (cpufault.c), run while jagAddressErrors is set.
extern bool jagAddressErrors;
void cpuRunFaults(u64 until);
void cpuFaultsInit(void);

// gpu.c, dsp.c: risc.inc built for each
void gpuPower(void);
void gpuRun(u64 until);
void gpuInterrupt(u32 n);
u32 gpuRegRead(u32 reg);
void gpuRegWrite(u32 reg, u32 v, bool self);
u32 gpuRamRead(u32 a);
void gpuRamWrite(u32 a, u32 v);
void gpuExec(u32 op);
void gpuFlush(void);
// The processor run an instruction at a time (gpuInterpret, dspInterpret), or by the interpreter's faster
// loop even where there is a recompiler (gpuPlain, dspPlain; riscplain.inc): CPU Emulation's choices.
void gpuInterpret(bool on);
void gpuPlain(bool on);
void dspPower(void);
void dspRun(u64 until);
void dspInterrupt(u32 n);
u32 dspRegRead(u32 reg);
void dspRegWrite(u32 reg, u32 v, bool self);
u32 dspRamRead(u32 a);
void dspRamWrite(u32 a, u32 v);
void dspExec(u32 op);
void dspFlush(void);
void dspInterpret(bool on);
void dspPlain(bool on);
// A word of a RISC processor's space as the 68000 (or the other processor) sees it; mask: the bits of
// the word being written.
u16 gpuBusRead16(u32 a);
void gpuBusWrite16(u32 a, u16 v, u16 mask);
u16 dspBusRead16(u32 a);
void dspBusWrite16(u32 a, u16 v, u16 mask);

// tom.c
void tomInit(void);
void tomPower(void);
void tomHiBegin(void);
// Called once a field with JAG_HI_LATER, when the picture's last line has been shown (or
// else when the field ends), to do jagHiQuarters and jagHiApply; if there's none, the core does them
// itself.
extern void (*jagHiSnapshot)(void);
u16 tomRead16(u32 a, int who);
void tomWrite16(u32 a, u16 v, u16 mask, int who);
void tomHalfLine(void);
void tomObjectStart(void);
void tomVideoInterrupt(void);
void tomTimer(void);
void tomInterrupt(int which);
void tomUpdateIrq(void);
// After a state is loaded: what is worked out from the registers.
void tomLoaded(void);

// blitter.c
u32 blitRead32(u32 a, int who);
void blitEvent(void);
void blitWrite32(u32 a, u32 v, int who);

// jerry.c
void jerryInit(void);
void jerryPower(void);
void jagEeSelect(struct Eeprom* e);
void jagEeClock(struct Eeprom* e);
void jerryUartSent(void);
void jerryUartArrived(void);
void jerryUartSlice(void);
u16 jerryRead16(u32 a, int who);
void jerryWrite16(u32 a, u16 v, u16 mask, int who);
void jerryTimer(int which);
void jerryI2s(void);
void jerryInterrupt(int which);
u32 jerrySerialRead(u32 a);
void jerrySerialWrite(u32 a, u32 v, int who);
void jerryAudioRun(u64 to);
// A stereo sample from the CD unit: taken in by the serial port, the DSP interrupted.
void jerrySerialIn(bool right, u16 word);
// The external interrupt input (the CD unit's).
void jerryExternal(void);
void jerryAudioFrame(void);

// cd.c
void cdPower(void);
u16 cdRead16(u32 a, int who);
void cdWrite16(u32 a, u16 v, u16 mask, int who);
void cdEvent(void);
void cdAnswerEvent(void);
// The lid opened (the drive stops and has no disc) or closed, around a frontend changing jagCdToc and
// jagCdRead to another disc or none (docs/OPEN-QUESTIONS.md, entry 39).
void cdLid(bool open);

// savecart.c: whether a save cartridge is in the CD unit's slot (set before jagPower), what it leaves
// in RAM once the unit's ROM has looked at the slot, and a write to it, which carries out a call.
extern bool jagSaveCart;
void saveCartInstall(void);
void saveCartWrite16(u32 a);

// The disc: its sectors and table of contents come from the frontend's side (jagCdRead and jagCdToc,
// set by whoever opens the disc), so the core doesn't depend on a disc library.
struct JagCdTrack {
	u8 number, session, control;
	i32 lba;  // of its first sector, the disc's first at 0
};
struct JagCdToc {
	u8 tracks, sessions;
	struct JagCdTrack track[100];
	i32 leadout[100];  // of each session, by its number
};
extern struct JagCdToc jagCdToc;
extern bool (*jagCdRead)(i32 lba, u8* sector);

#endif
