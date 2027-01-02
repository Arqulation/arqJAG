/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The machine: the bus, the 68000, what comes round by the clock, cartridges and programs, states.

#include "jag.h"

#include "crc32.h"

#include <stdlib.h>
#include <string.h>

struct Jaguar jag;
u8* jagRom;
u32 jagRomSize;
u32 jagRomMask = 0xffffff;  // which address lines the cartridge's ROMs decode
// The cartridge as loaded while jagRom is a view of it with its pages moved (jagCartPages).
static u8* romImage;
static u32 romImageSize, romImageMask;
const u8* jagBios;
i32 jagWaveRom[1024];
u32* jagVideo;
u32 jagVideoWidth, jagVideoHeight, jagVideoPixel;
u32* jagVideoHi;
bool jagHiRes;
struct HiRec* hiRec;
static struct HiRec* hiRecStore;
u8 hiPages[JAG_RAM_SIZE >> HI_PAGE_BITS];
u8 hiUnkept[JAG_RAM_SIZE >> HI_PAGE_BITS];
static struct HiRec* hiKept;
static bool hiMarked;
static u64 hiMarkNow, hiMarkBus;
i16 jagAudio[JAG_AUDIO_MAX * 2];
u32 jagAudioCount;
u8 jagPort[2];
u32 jagPads[8];
i32 jagRotaryTurn[2];

// A program for RAM, kept to be put there again at each power on, and where a cartridge or it starts.
static u8* program;
static u32 programSize, programLoad;
static u32 runAddress;
static bool headerMade;  // the cartridge has a header made for it, with none of the boot ROM's check data

static inline u32 be32(const u8* p) {
	return (u32) p[0] << 24 | (u32) p[1] << 16 | (u32) p[2] << 8 | p[3];
}

// ---- The clock

void jagSchedule(int event, u64 when) {
	jag.event[event] = when;
	u64 next = JAG_NEVER;
	for (int i = 0; i < EV_COUNT; i++) {
		if (jag.event[i] < next) {
			next = jag.event[i];
		}
	}
	jag.nextEvent = next;
}

void jagStall(u32 ticks) {
	jag.cpu.clock += ticks;
}

// Where each processor's last look in the log ended: its next is at a time a little later, so the
// cycle it wants is found from there in a step or two. The 68000's clock goes back when an interrupt
// lets it go on past a blit (cpuRaise), and what is found among those times depends on where the look
// starts: so a state keeps it.
static u64 jagCpuBusAt[2];

u32 jagCpuBus(int who, u64 when, u64* since, u32 hand, u32 romHand, u32 slow, u32 charge) {
	u64 const n = jag.cpu.busCount, first = n > JAG_CPU_LOG ? n - JAG_CPU_LOG : 0;
	// The first cycle that begins after when.
	u64 lo = jagCpuBusAt[who];
	lo = lo < first ? first : lo > n ? n : lo;
	if (lo < n && jag.cpu.busFrom[lo % JAG_CPU_LOG] <= when) {
		do {
			lo++;
		} while (lo < n && jag.cpu.busFrom[lo % JAG_CPU_LOG] <= when);
	} else {
		while (lo > first && jag.cpu.busFrom[(lo - 1) % JAG_CPU_LOG] > when) {
			lo--;
		}
	}
	jagCpuBusAt[who] = lo;
	u32 wait = 0;
	if (lo > first) {
		u32 const last = (u32) ((lo - 1) % JAG_CPU_LOG);
		u64 const to = jag.cpu.busTo[last];
		if (to > when) {
			wait = (u32) (to - when);
		}
		// After a cycle to the cartridge, slow ticks more, and romHand more if the bus is handed over. Two
		// probe programs run on a console have the DSP's reads of RAM take 40.6 ticks each with the
		// 68000 running in the cartridge and 17.5 with it running in RAM, the reads otherwise alike
		// (docs/OPEN-QUESTIONS.md, 11): those costs come with the cartridge, and the 68000 loses the
		// same in both.
		bool const rom = jag.cpu.busRom[last];
		wait += rom ? slow : 0;
		if (to > *since) {
			wait += hand + (rom ? romHand : 0);
			bool const wants = lo < n ? jag.cpu.busFrom[lo % JAG_CPU_LOG] < when + wait + charge : !jag.cpu.m68k.r.stop;
			if (wants) {
				jagStall(charge);
			}
		}
	}
	*since = when + wait;
	return wait;
}

// The DSP is above the graphics processor on the bus (the netlist notes, ARB.NET), and neither can take
// it in the middle of the other's access: each waits for the other's time on it, from the other's
// turn to ask (when it may be waiting for the 68000's cycle) to the end of its access. A console's
// probe has the two reading RAM together, beside a 68000 loop: the graphics processor's turns a third
// fewer than alone, the DSP's 4% (docs/OPEN-QUESTIONS.md, 11). The DSP is run first in each turn of
// the machine's (jagRunFrame), so the graphics processor finds the DSP's times in it.
// Where the last search in the other's times ended for each (the first begun after its when): its asks
// come in order, so the next search starts there.
static u32 jagRiscBusAt[2];

static void jagBusLooksForget(void) {
	memset(jagCpuBusAt, 0, sizeof(jagCpuBusAt));
	memset(jagRiscBusAt, 0, sizeof(jagRiscBusAt));
}

u32 jagRiscBusWait(int who, u64 when) {
	int const o = !who;
	u32 const n = jag.riscBusCount[o], first = n > JAG_RISC_LOG ? n - JAG_RISC_LOG : 0;
	u32 i = jagRiscBusAt[who];
	if (i < first || i > n) {
		i = n;
	}
	while (i < n && jag.riscBusFrom[o][i % JAG_RISC_LOG] <= when) {
		i++;
	}
	while (i > first && jag.riscBusFrom[o][(i - 1) % JAG_RISC_LOG] > when) {
		i--;
	}
	jagRiscBusAt[who] = i;
	if (i == first) {
		return 0;
	}
	// The last time begun by when, and those begun before the one before them ended.
	u64 t = when;
	for (i--; i < n && jag.riscBusFrom[o][i % JAG_RISC_LOG] <= t; i++) {
		u64 const to = jag.riscBusTo[o][i % JAG_RISC_LOG];
		if (to > t) {
			t = to;
		}
	}
	return (u32) (t - when);
}

u64 jagTime(int who) {
	switch (who) {
	case WHO_M68K: return jag.cpu.clock;
	case WHO_GPU: return jag.gpu.clock;
	case WHO_DSP: return jag.dsp.clock;
	default: return jag.now;
	}
}

static void runEvents(void) {
	for (int i = 0; i < EV_COUNT; i++) {
		u64 const when = jag.event[i];
		if (when > jag.now) {
			continue;
		}
		switch (i) {
		case EV_HALFLINE: tomHalfLine(); break;
		case EV_TOM_PIT: tomTimer(); break;
		case EV_JPIT1: jerryTimer(0); break;
		case EV_JPIT2: jerryTimer(1); break;
		case EV_I2S: jerryI2s(); break;
		case EV_CD: cdEvent(); break;
		case EV_CD_ANSWER: cdAnswerEvent(); break;
		case EV_BLIT: blitEvent(); break;
		case EV_UART_TX: jerryUartSent(); break;
		case EV_UART_RX: jerryUartArrived(); break;
		case EV_OP_START: tomObjectStart(); break;
		case EV_VI: tomVideoInterrupt(); break;
		}
		// One that didn't say when it comes next doesn't come again.
		if (jag.event[i] == when) {
			jagSchedule(i, JAG_NEVER);
		}
	}
}

// ---- The bus
//
// 000000 RAM (2 MB, seen again up to 7FFFFF), 800000 the cartridge, E00000 the boot ROM, F00000 Tom,
// F10000 Jerry. Everything is big-endian and a word wide here; bytes and longs are made of words.

static inline bool inButch(u32 a) {
	return jag.cd.present && a >= 0xdfff00 && a < 0xdfff40;
}

u16 jagRead16(u32 a, int who) {
	a &= 0xfffffe;
	if (a < 0x800000) {
		return ramRead16(a);
	}
	if (a < 0xe00000) {
		if (UNLIKELY(inButch(a))) {
			return cdRead16(a, who);
		}
		// The CD unit's ROM gives way to the unit's own cartridge slot, which reads as empty: the save
		// cartridge is made without its ROM, and what it leaves in RAM is put there when the unit's ROM
		// looks at the slot's header flags (savecart.c).
		if (UNLIKELY(jag.cd.slot)) {
			if (a == 0x800408 && who == WHO_M68K && jagSaveCart) {
				saveCartInstall();
			}
			return 0xffff;
		}
		// A cartridge of one, two or four megabytes doesn't decode the address lines above its size, so
		// it is seen again up to DFFFFF (docs/OPEN-QUESTIONS.md, 29).
		a = (a - 0x800000) & jagRomMask;
		return a < jagRomSize ? (u16) (jagRom[a] << 8 | jagRom[a + 1]) : 0xffff;
	}
	if (a < 0xe20000) {
		return jagBios ? (u16) (jagBios[a - 0xe00000] << 8 | jagBios[a - 0xe00000 + 1]) : 0xffff;
	}
	if (a >= 0xf00000 && a < 0xf10000) {
		return tomRead16(a, who);
	}
	if (a >= 0xf10000 && a < 0xf20000) {
		return jerryRead16(a, who);
	}
	return 0xffff;
}

void jagWrite16m(u32 a, u16 v, u16 mask, int who) {
	a &= 0xfffffe;
	if (a < JAG_RAM_SIZE) {
		u8* p = &jag.ram[a];
		if (mask & 0xff00) {
			p[0] = (u8) (v >> 8);
		}
		if (mask & 0x00ff) {
			p[1] = (u8) v;
		}
	} else if (a >= 0xf00000 && a < 0xf10000) {
		tomWrite16(a, v, mask, who);
	} else if (a >= 0xf10000 && a < 0xf20000) {
		jerryWrite16(a, v, mask, who);
	} else if (inButch(a)) {
		cdWrite16(a, v, mask, who);
	} else if (jag.cd.slot && jagSaveCart && a >= 0x800000 && a < 0xe00000) {
		saveCartWrite16(a);
	}
}

void jagWrite16(u32 a, u16 v, int who) {
	jagWrite16m(a, v, 0xffff, who);
}

u8 jagRead8(u32 a, int who) {
	u16 const v = jagRead16(a, who);
	return (u8) (a & 1 ? v : v >> 8);
}

void jagWrite8(u32 a, u8 v, int who) {
	jagWrite16m(a, (u16) (v << 8 | v), a & 1 ? 0x00ff : 0xff00, who);
}

u32 jagRead32(u32 a, int who) {
	a &= 0xfffffe;
	if (LIKELY(a < JAG_RAM_SIZE - 2)) {
		return ramRead32(a);
	}
	u32 const high = jagRead16(a, who);
	return high << 16 | jagRead16(a + 2, who);
}

void jagWrite32(u32 a, u32 v, int who) {
	a &= 0xfffffe;
	if (LIKELY(a < JAG_RAM_SIZE - 2)) {
		ramWrite32(a, v);
		return;
	}
	jagWrite16m(a, (u16) (v >> 16), 0xffff, who);
	jagWrite16m(a + 2, (u16) v, 0xffff, who);
}

void jagRunFrame(void) {
	u32 const quantum = jag.mode == MODE_EXACT ? 1 : jag.mode == MODE_BALANCED ? FINE_QUANTUM : 512;
	jag.frameDone = 0;
	jagAudioCount = 0;
	if (UNLIKELY(jagHiSampling)) {
		tomHiBegin();
	}
	for (int port = 0; port < 2; port++) {
		jag.jerry.rotaryTo[port] += jagPort[port] == JAG_PORT_ROTARY ? jagRotaryTurn[port] : 0;
	}
	while (!jag.frameDone) {
		u64 until = jag.now + (jag.now < jag.fineUntil ? FINE_QUANTUM : quantum);
		if (until > jag.nextEvent) {
			until = jag.nextEvent;
		}
		// Linked: up to the end of the link's slice.
		u64 const slice = jag.jerry.uart.sliceStart + JAG_LINK_SLICE;
		if (jagLinked && jagLinkTick && until > slice) {
			until = slice > jag.now ? slice : jag.now;
		}
		cpuRun(until);
		// Exact: the others follow the 68000 an instruction at a time.
		if (jag.mode == MODE_EXACT && jag.cpu.clock > until) {
			until = jag.cpu.clock;
		}
		// Fast: the 68000 has just written to the graphics or sound processor (cpuWrite); the others
		// come up to that point, and a stretch of short turns follows.
		if (jag.cpuYield) {
			jag.cpuYield = 0;
			if (jag.cpu.clock < until) {
				until = jag.cpu.clock;
			}
		}
		if (until > jag.nextEvent) {
			until = jag.nextEvent;
		}
		if (until < jag.now) {
			until = jag.now;
		}
		// The DSP first: it is above the graphics processor on the bus (jagRiscBus).
		dspRun(until);
		gpuRun(until);
		jag.now = until;
		while (jag.nextEvent <= jag.now) {
			runEvents();
		}
		if (jagLinked && jagLinkTick && jag.now >= slice) {
			jagLinkTick();
			jerryUartSlice();
		}
	}
	jerryAudioFrame();
}

// ---- The 2x picture

// The record begun again: no pixel has one.
void hiClear(void) {
	if (hiRecStore) {
		memset(hiRecStore, 0, JAG_RAM_SIZE * sizeof(struct HiRec));
	}
	memset(hiPages, 0, sizeof(hiPages));
	memset(hiUnkept, 0, sizeof(hiUnkept));
	hiMarked = false;
	blitHiForget();
}

// The record isn't in a state, but run-ahead loads the state it has just saved every frame, and what the
// frame run ahead drew over would then have lost its record. So from each save or load on, a page of
// records is kept before its first write, and loading that same state again puts those pages back. Any
// other state leaves the record as it is: a pixel whose value differs has none until it is drawn again.
static void hiMark(void) {
	if (!hiRec) {
		return;
	}
	if (!hiKept) {
		hiKept = calloc(JAG_RAM_SIZE, sizeof(struct HiRec));
		if (!hiKept) {
			return;
		}
	}
	memset(hiUnkept, 1, sizeof(hiUnkept));
	hiMarked = true;
	hiMarkNow = jag.now;
	hiMarkBus = jag.cpu.busCount;
}

void hiKeepPage(u32 page) {
	u32 const first = page << HI_PAGE_BITS;
	memcpy(&hiKept[first], &hiRec[first], sizeof(struct HiRec) << HI_PAGE_BITS);
	hiUnkept[page] = 0;
}

static void hiLoaded(void) {
	if (hiRec && hiMarked && hiMarkNow == jag.now && hiMarkBus == jag.cpu.busCount) {
		for (u32 page = 0; page < JAG_RAM_SIZE >> HI_PAGE_BITS; page++) {
			if (!hiUnkept[page]) {
				u32 const first = page << HI_PAGE_BITS;
				memcpy(&hiRec[first], &hiKept[first], sizeof(struct HiRec) << HI_PAGE_BITS);
			}
		}
	}
	hiMark();
}

// Its memory is taken the first time it is turned on and kept. Turned on again, it starts from no
// record: blits made while it was off didn't keep the record up to date.
void jagSetHiRes(bool on) {
	if (on && !hiRecStore) {
		jagVideoHi = calloc((size_t) JAG_HI_WIDTH * JAG_HI_HEIGHT, sizeof(u32));
		hiRecStore = calloc(JAG_RAM_SIZE, sizeof(struct HiRec));
		if (!jagVideoHi || !hiRecStore) {
			free(jagVideoHi);
			free(hiRecStore);
			jagVideoHi = NULL;
			hiRecStore = NULL;
			on = false;
		}
	}
	if (on && !jagHiRes) {
		hiClear();
	}
	jagHiRes = on;
	hiRec = on ? hiRecStore : NULL;
}

// ---- Cartridges and programs

void jagInit(void) {
	if (!jagVideo) {
		jagVideo = calloc(JAG_VIDEO_WIDTH * JAG_VIDEO_HEIGHT, sizeof(u32));
	}
	tomInit();
	jerryInit();
	memset(&jag, 0, sizeof(jag));
	memset(jag.jerry.eeprom.data, 0xff, sizeof(jag.jerry.eeprom.data));
	jagSetEeprom(6);
}

static void unload(void);

void jagFree(void) {
	unload();
	jagHiRes = false;
	hiRec = NULL;
	free(hiRecStore);
	hiRecStore = NULL;
	free(jagVideoHi);
	jagVideoHi = NULL;
	free(jagVideo);
	jagVideo = NULL;
}

u32 jagProgramCrc(void) {
	if (romImage && romImageSize > 0x2000) {
		u32 const size = romImageSize - 0x2000;
		return arqCrc32(romImage + 0x2000, size < 0x10000 ? size : 0x10000);
	}
	if (jagRomSize > 0x2000) {
		u32 const size = jagRomSize - 0x2000;
		return arqCrc32(jagRom + 0x2000, size < 0x10000 ? size : 0x10000);
	}
	return program ? arqCrc32(program, programSize < 0x10000 ? programSize : 0x10000) : 0;
}

// Programs that use a larger EEPROM than the 93C46 Atari's cartridges have, by jagProgramCrc: each was
// seen reading it with 8 or 10 address bits before it ever unlocks it, so its size has to be known from
// the start (docs/OPEN-QUESTIONS.md, 22).
static const struct {
	u32 crc;
	u8 bits;
} largerEeproms[] = {
	{ 0xf09cec28, 8 }, { 0x159f1989, 8 }, { 0xf7429d3e, 10 }, { 0x9d9d6c2e, 10 }, { 0xf613940d, 10 },
	{ 0xdcfd18b7, 8 }, { 0x49743b89, 10 }, { 0xe62db517, 10 }, { 0x0e77307d, 10 },
};

void jagSetEeprom(int bits) {
	struct Eeprom* const e = &jag.jerry.eeprom;
	e->guessed = 0;
	if (!bits) {
		u32 const crc = jagProgramCrc();
		bits = 6;
		e->guessed = 1;
		for (unsigned i = 0; i < sizeof(largerEeproms) / sizeof(largerEeproms[0]); i++) {
			if (largerEeproms[i].crc == crc) {
				bits = largerEeproms[i].bits;
				e->guessed = 0;
			}
		}
	}
	if (bits != 8 && bits != 10) {
		bits = 6;
	}
	e->addressBits = (u8) bits;
	e->words = (u16) (1u << bits);
}

// The GameDrive's makers give its page register in their programming notes: each of the six 1 MB
// pages from 800000 shows one of the 16 1 MB banks of the memory on the cartridge. A cartridge
// with pages moved is read through a 6 MB copy, which every reader of jagRom sees: the banks
// past the end of the image read as FF (the drive's memory, unlike a cartridge's ROMs, has no
// mirrors), and as soon as the pages are back as they were the image is read as it is again.
void jagCartPages(void) {
	u32 const pages = jag.cartPages & 0xffffff;
	if (pages == 0x543210) {
		if (romImage) {
			free(jagRom);
			jagRom = romImage;
			jagRomSize = romImageSize;
			jagRomMask = romImageMask;
			romImage = NULL;
		}
		return;
	}
	if (!romImage) {
		if (!jagRomSize) {
			return;  // no cartridge: the CD unit's own slot
		}
		u8* const view = malloc(JAG_ROM_MAX + 8);
		if (!view) {
			return;
		}
		romImage = jagRom;
		romImageSize = jagRomSize;
		romImageMask = jagRomMask;
		jagRom = view;
		jagRomSize = JAG_ROM_MAX;
		jagRomMask = 0xffffff;
	}
	for (u32 p = 0; p < 6; p++) {
		u32 const from = (pages >> (4 * p) & 15) << 20;
		u8* const to = jagRom + (p << 20);
		u32 const have = from < romImageSize ? (romImageSize - from < 0x100000 ? romImageSize - from : 0x100000) : 0;
		memcpy(to, romImage + from, have);
		memset(to + have, 0xff, 0x100000 - have);
	}
	memset(jagRom + JAG_ROM_MAX, 0xff, 8);
}

static void unload(void) {
	if (romImage) {
		free(jagRom);
		jagRom = romImage;
		romImage = NULL;
	}
	free(jagRom);
	free(program);
	jagRom = NULL;
	program = NULL;
	jagRomSize = 0;
	jagRomMask = 0xffffff;
	programSize = 0;
	headerMade = false;
}

static bool loadProgram(const u8* code, size_t have, u32 size, u32 load, u32 run) {
	if (size > have) {
		size = (u32) have;
	}
	if (!size || load >= JAG_RAM_SIZE || size > JAG_RAM_SIZE - load) {
		return false;
	}
	program = malloc(size);
	if (!program) {
		return false;
	}
	memcpy(program, code, size);
	programSize = size;
	programLoad = load;
	runAddress = run;
	return true;
}

// A program linked to run from the cartridge (its text at 802000 or above): a cartridge is made with
// it at its address, behind a header made for it that gives its run address, as for a cartridge read
// out without its first 2000 bytes.
static bool loadCartridgeProgram(const u8* code, size_t have, u32 size, u32 load, u32 run) {
	if (size > have) {
		size = (u32) have;
	}
	if (!size || load < 0x802000 || load >= 0x800000 + JAG_ROM_MAX || size > 0x800000 + JAG_ROM_MAX - load) {
		return false;
	}
	u32 const at = load - 0x800000;
	jagRomSize = (at + size + 1) & ~1u;
	jagRom = calloc(1, jagRomSize + 8);
	if (!jagRom) {
		jagRomSize = 0;
		return false;
	}
	memset(jagRom, 0xff, at);
	memcpy(jagRom + at, code, size);
	u8 const header[8] = { 4, 4, 4, 4, (u8) (run >> 24), (u8) (run >> 16), (u8) (run >> 8), (u8) run };
	memcpy(jagRom + 0x400, header, sizeof(header));
	runAddress = run;
	headerMade = true;
	return true;
}

bool jagLoad(const u8* data, size_t size) {
	unload();
	if (hiRec) {
		hiClear();
	}
	if (!data || !size) {
		runAddress = 0;
		return true;
	}
	// An Atari linker absolute file: its text and data go to the address in its header, in RAM or in
	// the cartridge.
	if (size > 0x24 && data[0] == 0x60 && data[1] == 0x1b) {
		u32 const load = be32(data + 0x16);
		return (load >= 0x800000 ? loadCartridgeProgram : loadProgram)(data + 0x24, size - 0x24, be32(data + 2) + be32(data + 6), load, load);
	}
	// A COFF file: sizes, entry and text address in its optional header, the first section's place in
	// the file in that section's header.
	if (size > 0xa8 && data[0] == 0x01 && data[1] == 0x50) {
		u32 at = be32(data + 0x44);
		if (at < 0x30 || at >= size) {
			at = 0xa8;
		}
		u32 const load = be32(data + 0x28);
		return (load >= 0x800000 ? loadCartridgeProgram : loadProgram)(data + at, size - at, be32(data + 0x18) + be32(data + 0x1c), load,
			be32(data + 0x24));
	}
	// A debugging server's file: its length, when the header gives none, is the rest of the file.
	if (size > 0x2e && !memcmp(data + 0x1c, "JAGR", 4)) {
		u32 const length = be32(data + 0x26);
		return loadProgram(data + 0x2e, size - 0x2e, length ? length : (u32) (size - 0x2e), be32(data + 0x22), be32(data + 0x2a));
	}
	// A cartridge read out without its first 2000 bytes (the boot ROM's check data and the header) is
	// that much short of a power of two, or from a megabyte up of a whole number of 20000-byte blocks
	// (1.5 and 6 megabytes are made, and more with banks), and has no header of its own at 400: its
	// code goes to 802000 behind a header made for it. This comes before the test for plain code,
	// which one short of 100000 bytes would otherwise pass.
	u32 const start = size >= 0x408 ? be32(data + 0x404) : 0;
	bool const headed = size >= 0x408 && data[0x400] == data[0x401] && data[0x400] == data[0x402] && data[0x400] == data[0x403] &&
		start >= 0x800000 && start < 0xe00000;
	size_t const whole = size + 0x2000;
	bool const headerless = !headed && size >= 0x1e000 && (!(whole & (whole - 1)) || (whole >= 0x100000 && !(whole & 0x1ffff)));
	bool const cartridge = headerless || size >= 0x100000 || (size >= 0x2000 && start >= 0x800000 && start < 0xe00000);
	if (!cartridge) {
		// Plain code, for 4000.
		return loadProgram(data, size, (u32) size, 0x4000, 0x4000);
	}
	u32 const skip = headerless ? 0x2000 : 0;
	if (size + skip > JAG_ROM_MAX) {
		size = JAG_ROM_MAX - skip;
	}
	jagRomSize = (u32) (size + skip + 1) & ~1u;
	jagRom = calloc(1, jagRomSize + 8);
	if (!jagRom) {
		jagRomSize = 0;
		return false;
	}
	memcpy(jagRom + skip, data, size);
	jagRomMask = jagRomSize >= 0x100000 && !(jagRomSize & (jagRomSize - 1)) ? jagRomSize - 1 : 0xffffff;
	if (headerless) {
		static const u8 header[8] = { 4, 4, 4, 4, 0x00, 0x80, 0x20, 0x00 };
		memset(jagRom, 0xff, skip);
		memcpy(jagRom + 0x400, header, sizeof(header));
		runAddress = 0x802000;
		headerMade = true;
		return true;
	}
	runAddress = start >= 0x800000 && start < 0xe00000 ? start : 0x802000;
	return true;
}

void jagSetBios(const u8* bios) {
	jagBios = bios;
}

// The video registers as the boot ROM leaves them, for a start without it.
static void bootVideo(void) {
	static const u16 ntsc[][2] = {
		{ T_HP, 844 }, { T_HBB, 1713 }, { T_HBE, 125 }, { T_HDE, 1665 }, { T_HDB1, 203 }, { T_HDB2, 203 }, { T_VP, 523 },
		{ T_VBE, 24 }, { T_VDB, 38 }, { T_VDE, 518 }, { T_VBB, 500 }, { T_VS, 517 }, { T_HS, 1741 }, { T_HVS, 651 },
		{ T_HEQ, 784 }, { T_VEB, 511 }, { T_VEE, 6 },
	};
	static const u16 pal[][2] = {
		{ T_HP, 850 }, { T_HBB, 1711 }, { T_HBE, 158 }, { T_HDE, 1665 }, { T_HDB1, 203 }, { T_HDB2, 203 }, { T_VP, 623 },
		{ T_VBE, 34 }, { T_VDB, 38 }, { T_VDE, 518 }, { T_VBB, 600 }, { T_VS, 618 }, { T_HS, 1749 }, { T_HVS, 601 },
		{ T_HEQ, 787 }, { T_VEB, 613 }, { T_VEE, 6 },
	};
	const u16 (*table)[2] = jag.pal ? pal : ntsc;
	for (unsigned i = 0; i < sizeof(ntsc) / sizeof(ntsc[0]); i++) {
		jag.tom.reg[table[i][0]] = table[i][1];
	}
}

void jagPower(bool pal, int mode) {
	struct Eeprom const eeprom = jag.jerry.eeprom;
	// The CD unit's save memory keeps what it holds too (cdPower settles the rest).
	// So does the save cartridge's flash.
	u8 unitSave[128];
	static u8 cartSave[sizeof(jag.saveCartFlash)];
	memcpy(unitSave, jag.cd.eeprom.data, sizeof(unitSave));
	memcpy(cartSave, jag.saveCartFlash, sizeof(cartSave));
	u8 const cd = jag.cd.present;
	memset(&jag, 0, sizeof(jag));
	memcpy(jag.cd.eeprom.data, unitSave, sizeof(unitSave));
	memcpy(jag.saveCartFlash, cartSave, sizeof(cartSave));
	jagBusLooksForget();
	jag.jerry.eeprom = eeprom;
	jag.jerry.eeprom.state = 0;
	jag.jerry.eeprom.count = 0;
	jag.jerry.eeprom.writable = 0;
	jag.jerry.eeprom.out = 1;
	jag.jerry.eeprom.in = 0;
	jag.jerry.eeprom.shift = 0;
	jag.jerry.eeprom.address = 0;
	jag.cd.present = cd;
	jag.pal = pal;
	jag.mode = (u8) mode;
	jag.clockRate = pal ? JAG_CLOCK_PAL : JAG_CLOCK_NTSC;
	jag.cartPages = 0x543210;
	jagCartPages();
	for (int i = 0; i < EV_COUNT; i++) {
		jag.event[i] = JAG_NEVER;
	}
	jag.nextEvent = JAG_NEVER;
	cpuPower();
	gpuPower();
	dspPower();
	// The boot ROM, when there is one and a cartridge for it to start (or nothing at all); otherwise
	// the cartridge or program is started as the boot ROM would leave the machine. A cartridge made
	// here (from an image without its first 2000 bytes, or round a program linked to run from the
	// cartridge) has none of the check data the boot ROM wants, so it is started the same way.
	u32 stack, pc;
	if (jagBios && !program && !headerMade) {
		stack = be32(jagBios);
		pc = be32(jagBios + 4);
	} else {
		jag.hleBoot = 1;
		if (program) {
			memcpy(&jag.ram[programLoad], program, programSize);
		}
		// A cartridge gets the stack the boot ROM starts it with; a program loaded into RAM, which
		// may sit at 4000, gets the top of RAM.
		stack = program ? JAG_RAM_SIZE : 0x4000;
		pc = runAddress;
		ramWrite32(0, stack);
		ramWrite32(4, pc);
		// The cartridge's first header byte says how wide its ROM is.
		jag.tom.reg[T_MEMCON1] = (u16) (0x1861 | (jagRomSize > 0x400 ? jagRom[0x400] & 0x06 : 0x04));
		jag.tom.reg[T_MEMCON2] = 0x35cc;
		bootVideo();
		jag.tom.reg[T_VMODE] = 0x06c1;
		jag.tom.opOff = 1;
		// JOYSTICK: sound on (bit 8), which some programs leave to the boot ROM. A cartridge finds the
		// register as the boot ROM's last look at the pads left it.
		jag.jerry.joyOut = program ? 0x0100 : 0x8107;
	}
	tomPower();
	jerryPower();
	cdPower();
	cpuStart(stack, pc);
}

// ---- States: a header, then the machine as it stands.

static const char stateMagic[8] = { 'a', 'r', 'q', 'J', 'A', 'G', 0, 2 };
// A state is the whole of jag, so a change to its size refuses every state saved before it. A new field goes
// in a hole, where older states have zero. (A 32-bit x86 lays it out its own way.)
struct AlignOf {
	u8 before;
	u64 it;
};
_Static_assert(offsetof(struct AlignOf, it) != 8 || sizeof(jag) == 2268064, "the size of save states changed: older ones won't load");

size_t jagStateSize(void) {
	return sizeof(stateMagic) + sizeof(u32) + sizeof(jag);
}

void jagStateSave(void* to) {
	u8* p = to;
	for (int who = 0; who < 2; who++) {
		u64 const back = jag.cpu.busCount - jagCpuBusAt[who];
		u32 const riscBack = jag.riscBusCount[!who] - jagRiscBusAt[who];
		jag.cpu.cpuBusBack[who] = (u16) (back < JAG_CPU_LOG ? back : JAG_CPU_LOG);
		jag.cpu.riscBusBack[who] = (u8) (riscBack < JAG_RISC_LOG ? riscBack : JAG_RISC_LOG);
	}
	u32 const size = sizeof(jag);
	memcpy(p, stateMagic, sizeof(stateMagic));
	memcpy(p + sizeof(stateMagic), &size, sizeof(size));
	memcpy(p + sizeof(stateMagic) + sizeof(size), &jag, sizeof(jag));
	hiMark();
}

bool jagStateLoad(const void* from, size_t size) {
	const u8* p = from;
	u32 stored;
	if (size < jagStateSize() || memcmp(p, stateMagic, sizeof(stateMagic))) {
		return false;
	}
	memcpy(&stored, p + sizeof(stateMagic), sizeof(stored));
	if (stored != sizeof(jag)) {
		return false;
	}
	u8 const mode = jag.mode, cd = jag.cd.present;
	memcpy(&jag, p + sizeof(stateMagic) + sizeof(stored), sizeof(jag));
	// The mode is the frontend's, not the state's, and a state can't unplug the CD unit; and what
	// indexes an array is kept inside it, whatever the file says.
	jag.mode = mode;
	jag.cd.present = cd;
	cpuLoaded();
	jag.gpu.bank &= 32;
	jag.dsp.bank &= 32;
	jag.tom.writing &= 1;
	jag.cd.responseAt &= 511;
	jag.cd.fifoAt &= 30;
	jag.cd.fifoCount &= 0xfe;
	jag.cd.word &= 1;
	if (jag.blit.busyUntil > jag.now + 0x800000) {
		jag.blit.busyUntil = jag.now;
	}
	if (jag.cd.responseCount + jag.cd.responseComing > 512) {
		jag.cd.responseCount = jag.cd.responseComing = 0;
	}
	if (jag.cd.fifoCount > 32) {
		jag.cd.fifoCount = 0;
	}
	if (jag.cd.sectorAt > 2352) {
		jag.cd.sectorAt = 2352;
	}
	if (jag.tom.width > JAG_VIDEO_WIDTH) {
		jag.tom.width = JAG_VIDEO_WIDTH;
	}
	if (jag.tom.height > JAG_VIDEO_HEIGHT) {
		jag.tom.height = JAG_VIDEO_HEIGHT;
	}
	for (int who = 0; who < 2; who++) {
		u64 const n = jag.cpu.busCount, back = jag.cpu.cpuBusBack[who];
		u32 const m = jag.riscBusCount[!who], riscBack = jag.cpu.riscBusBack[who];
		jagCpuBusAt[who] = n > back ? n - back : 0;
		jagRiscBusAt[who] = m > riscBack ? m - riscBack : 0;
	}
	jag.jerry.uart.queueAt %= JAG_LINK_MAX;
	if (jag.jerry.uart.queueCount > JAG_LINK_MAX) {
		jag.jerry.uart.queueCount = JAG_LINK_MAX;
	}
	if (jag.jerry.eeprom.addressBits != 8 && jag.jerry.eeprom.addressBits != 10) {
		jag.jerry.eeprom.addressBits = 6;
	}
	jag.jerry.eeprom.words = (u16) (1u << jag.jerry.eeprom.addressBits);
	jag.cd.eeprom.addressBits = 6;
	jag.cd.eeprom.words = 64;
	jagCartPages();
	gpuFlush();
	dspFlush();
	tomLoaded();
	hiLoaded();
	return true;
}
