/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The 68000: Arqulators' core (cpu/m68k) built with the Jaguar's bus and clock. It is a file of its own because
// the core's instructions make one very large function, which is compiled once and left alone.

#include "jag.h"

#include <string.h>

// It runs ahead of the others within a turn, so before it touches a RISC processor's memory or
// registers that processor is brought up to the 68000's time.

// Never past the next event, though: a blit or the object processor can hold the 68000 for
// thousands of clocks in the middle of an instruction, and a processor run that far ahead would
// take its interrupts that much late.

// What that processor does may hold the 68000 off the bus (a blit it starts, jagStall). The 68000's
// cycle then begins when it has the bus, so the start noted for the others (cpuBusNote), from, is
// returned moved on as far. Noted from before, the cycle would cover the whole blit, and the RISC
// processors, which go in between a blit's cycles (jagRamTurn), would wait the blit out with their
// interrupts held off: a disc's movie lost the CD unit's data so and stopped.
static NOINLINE u64 cpuSync(u32 a, u64 from) {
	u64 const before = jag.cpu.clock;
	u64 const until = jag.cpu.clock < jag.nextEvent ? jag.cpu.clock : jag.nextEvent;
	if (a >= 0xf10000) {
		if (a >= 0xf1a000 && a < 0xf1e000) {
			dspRun(until);
		}
	} else if ((a & ~0x8000u) >= 0xf02000 && (a & ~0x8000u) < 0xf04000) {
		gpuRun(until);
	}
	return from + (jag.cpu.clock - before);
}

// ---- The bus
//
// A cycle of the 68000's is four of its clocks, eight ticks, when it is answered at once. Tom answers
// it, and by the manual's timing diagram for a ROM read that takes: a tick in which the address strobe
// is seen, a tick to decode the address, the memory's own cycles, and then the acknowledge, which the
// 68000 looks for once a clock (first two and a half clocks into its cycle) and follows with a clock
// and a half more. The address strobe falls a clock into the 68000's cycle, so with a memory of m
// ticks the acknowledge is there 4 + m ticks in, is seen at the first odd tick a tick or more after
// that, and the cycle ends three ticks later: m more ticks than the 68000's eight when m is even, m + 1
// when it is odd. That is 10 ticks for RAM in page mode (m is 2) and 18 for ROM at the ten cycles
// MEMCON1 is reset to. Jerry is one of MEMCON1's external peripherals, with their cycle time. Tom's
// own registers and the graphics processor's RAM are taken to answer with no memory cycle, in the
// 68000's own eight ticks. See docs/OPEN-QUESTIONS.md for what isn't known here and what was tried.

enum { CPU_RAM_WAIT = 2 };

// A cycle noted for the others (jagCpuBus): it began eight ticks before the access (M68K_WAIT), ends now,
// and was or wasn't to the cartridge.
static inline void cpuBusNote(u64 from, u32 a) {
	u32 const i = (u32) (jag.cpu.busCount++ % JAG_CPU_LOG);
	jag.cpu.busRom[i] = a - 0x800000 < 0x700000;
	jag.cpu.busFrom[i] = from;
	jag.cpu.busTo[i] = jag.cpu.clock;
}

// The RAM: a cycle on the row open, or opening another (the memory's cycle 2 ticks more by MEMCON1's
// DRAM speed, and the 68000 sees the acknowledge at its next odd tick: see above).
static inline void cpuRamWait(u32 a) {
	u32 const row = jagDramRow(a);
	if (LIKELY(row == jag.cpu.row)) {
		jag.cpu.clock += CPU_RAM_WAIT;
		return;
	}
	jag.cpu.row = row;
	u32 const m = CPU_RAM_WAIT + jagDramOpen();
	jag.cpu.clock += m + (m & 1);
}

// ROM is a cartridge or the boot ROM; MEMCON1's bits 3 and 4 give it 10, 8, 6 or 5 ticks, and bit 7 two.
static inline u32 cpuRomWait(void) {
	static const u8 wait[4] = { 10, 8, 6, 6 };
	u32 const memcon = jag.tom.reg[T_MEMCON1];
	return memcon & 0x80 ? 2 : wait[memcon >> 3 & 3];
}

// MEMCON1's bits 11 and 12 give a peripheral 18, 10, 4 or 6 ticks.
static NOINLINE void cpuIoWait(void) {
	static const u8 wait[4] = { 18, 10, 4, 6 };
	jag.cpu.clock += wait[jag.tom.reg[T_MEMCON1] >> 11 & 3];
}

static inline u16 cpuRead(u32 a) {
	u64 from = jag.cpu.clock - 8;
	if (LIKELY(a < JAG_RAM_SIZE)) {
		cpuRamWait(a);
		cpuBusNote(from, a);
		return ramRead16(a);
	}
	if (a >= 0xf00000) {
		from = cpuSync(a, from);
		if (a >= 0xf10000) {
			cpuIoWait();
		}
	} else {
		if (a < 0x800000) {
			cpuRamWait(a);
		} else {
			jag.cpu.clock += cpuRomWait();
		}
		cpuBusNote(from, a);
		// The cartridge, where most programs run, read here as jagRead16 reads it.
		u32 const c = a & 0xfffffe;
		if (c >= 0x800000 && c < 0xdfff00 && !jag.cd.slot) {
			u32 const at = (c - 0x800000) & jagRomMask;
			return at < jagRomSize ? (u16) (jagRom[at] << 8 | jagRom[at + 1]) : 0xffff;
		}
		return jagRead16(a, WHO_M68K);
	}
	cpuBusNote(from, a);
	return jagRead16(a, WHO_M68K);
}

// A write's data strobes come a clock after its address strobe, and the RAM's cycle waits for them
// (a console's 68000 writes RAM 2 ticks a word slower than it reads it). A peripheral's cycle, which
// MEMCON1 times from the address strobe, is taken not to: with it, the sound program four cartridge
// images share starts its processor where its first interrupt finds its registers unset
// (docs/OPEN-QUESTIONS.md, 28).
enum { CPU_WRITE_WAIT = 2 };

static inline void cpuWrite(unsigned upper, unsigned lower, u32 a, u16 v) {
	u64 from = jag.cpu.clock - 8;
	if (LIKELY(a < JAG_RAM_SIZE)) {
		jag.cpu.clock += CPU_WRITE_WAIT;
		cpuRamWait(a);
		cpuBusNote(from, a);
		u8* p = &jag.ram[a & ~1u];
		if (upper) {
			p[0] = (u8) (v >> 8);
		}
		if (lower) {
			p[1] = (u8) v;
		}
		return;
	}
	if (a >= 0xf00000) {
		from = cpuSync(a, from);
		if (a >= 0xf10000) {
			cpuIoWait();
		}
	} else if (a < 0x800000) {
		jag.cpu.clock += CPU_WRITE_WAIT;
		cpuRamWait(a);
	} else {
		jag.cpu.clock += cpuRomWait();
	}
	cpuBusNote(from, a);
	jagWrite16m(a, v, (u16) ((upper ? 0xff00 : 0) | (lower ? 0x00ff : 0)), WHO_M68K);
	// Fast: a write to either RISC processor starts or lengthens a stretch of short turns, and when
	// one isn't already running ends the 68000's turn here (jagRunFrame).
	if (jag.mode == MODE_FAST && a >= 0xf02000 &&
		(((a & ~0x8000u) >= 0xf02000 && (a & ~0x8000u) < 0xf04000) || (a >= 0xf1a000 && a < 0xf1e000))) {
		if (jag.cpu.clock >= jag.fineUntil) {
			jag.cpuYield = 1;
		}
		jag.fineUntil = jag.cpu.clock + FINE_STRETCH;
	}
}

// The 68000's clock is half the system clock.
#define m68k jag.cpu.m68k
#define M68K_IDLE(clocks) (jag.cpu.clock += 2 * (clocks))
#define M68K_WAIT(clocks) (jag.cpu.clock += 2 * (clocks))
#define M68K_READ(upper, lower, address, data) ((void) (upper), (void) (lower), cpuRead(address))
#define M68K_WRITE(upper, lower, address, data) cpuWrite((upper), (lower), (address), (data))
// TAS writes: cartridges keep their busy flags with it (the Mega Drive's bus, where the shared core
// comes from, is the one that loses the write).
#define M68K_LOCKABLE true
// Tom answers the interrupt acknowledge with a vector, so the cycle is an ordinary one of four clocks
// (the User's Manual's 44 clocks for an interrupt count it so).
#define M68K_IACK(level) ((void) (level), jag.cpu.clock += 2 * 4)
#include "m68k.inc"

// Tom's one interrupt line is level 2, and its vector is 64 (the long at 100).
void cpuRun(u64 until) {
	while (jag.cpu.clock < until && jag.cpu.clock < jag.nextEvent && !jag.cpuYield) {
		jag.cpu.held = 0;
		if (jag.cpu.irq && m68k.r.i < 2) {
			m68kInterrupt(64, 2);
			continue;
		}
		if (m68k.r.stop) {
			jag.cpu.clock = until < jag.nextEvent ? until : jag.nextEvent;
			return;
		}
		m68kInstruction();
	}
}

void cpuPower(void) {
	m68kPower();
}

// Started as a reset would: the stack pointer and the program counter given, the first two words
// fetched.
void cpuStart(u32 stack, u32 pc) {
	m68k.r.a[7] = stack;
	m68k.r.pc = pc;
	m_prefetch();
	m_prefetch();
	jag.cpu.clock = 0;
}
