/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The Jaguar's RISC processor (the GPU in Tom, the DSP in Jerry), written from the Jaguar Technical
// Reference Manual's instruction set, for the chip that includes this. Before it, the includer defines:
//   CHIP                       its struct Risc (an lvalue)
//   RISC_DSP                   0 for the GPU, 1 for the DSP (their own instructions, the 40-bit accumulator,
//                              the sixth interrupt)
//   RISC_NAME(x)               its names: gpu##x or dsp##x
//   RISC_RAM                   its local RAM, an array of longs in the host's byte order
//   RISC_RAM_BASE, _SIZE       where that RAM is, and its size in bytes (a power of two)
//   RISC_MODE                  MODE_EXACT, MODE_BALANCED or MODE_FAST
//   RISC_EXT_READ8/16/32(a), RISC_EXT_WRITE8/16/32(a, v)   the bus outside the chip
// and these functions, by its names:
//   IsLocal(a)                 whether a is in the chip's own 32-bit space besides the RAM
//   LocalRead(a), LocalWrite(a, v)   a long there
//   CpuInt()                   CTRL's bit 1 written: the 68000 interrupted
// It gets Power, Run, Interrupt, RegRead, RegWrite, RamRead, RamWrite and Exec.
//
// Time: each instruction moves CHIP.clock on by the ticks below, and by what it waits for in the
// pipeline (Stall). The manual's pipeline and the netlist notes: one tick an instruction; a taken jump
// refills the pipeline; an indexed load works its address out first and an indexed store reads it a
// tick late; the divider takes sixteen ticks of its own; a console runs a four-instruction loop in
// its own RAM (a jump taken among them) in seven.
enum {
	RISC_T_PLAIN = 1,      // nothing written back
	RISC_T_WRITE = 1,      // a register written
	RISC_T_MOVEI = 3,
	RISC_T_LOAD = 1,       // from local RAM
	RISC_T_STORE = 1,
	RISC_T_EXT_LOAD = 9,   // from the bus outside
	RISC_T_EXT_STORE = 6,
	RISC_T_JUMP = 2,       // more, when a JUMP is taken
	RISC_T_JR = 3,         // more, when a JR is taken
	RISC_T_DIV = 18,
	RISC_T_INTERRUPT = 6,
};

// The pipeline's interlocks (the manual's and the netlist notes' scoreboard, one instruction deep).
// What each instruction does with registers: reads n, m, R14 or R15; writes n in the write-back stage,
// or loads it; is a load or store; sets or uses the flags; is a jump (using the flags when it has a
// condition).
enum {
	RISC_RN = 1, RISC_RM = 2, RISC_R14 = 4, RISC_R15 = 8, RISC_WB = 16, RISC_LD = 32, RISC_MEM = 64, RISC_SETF = 128,
	RISC_USEF = 256, RISC_JMP = 512,
	RISC_ALU2 = RISC_RN | RISC_RM | RISC_WB | RISC_SETF, RISC_ALU1 = RISC_RN | RISC_WB | RISC_SETF,
};
static const u16 RISC_NAME(Uses)[64] = {
	RISC_ALU2, RISC_ALU2 | RISC_USEF, RISC_ALU1, RISC_RN | RISC_WB, RISC_ALU2, RISC_ALU2 | RISC_USEF, RISC_ALU1,
	RISC_RN | RISC_WB, RISC_ALU1, RISC_ALU2, RISC_ALU2, RISC_ALU2, RISC_ALU1, RISC_RN | RISC_SETF, RISC_ALU1, RISC_ALU1,
	// 16: MULT, IMULT, IMULTN, RESMAC, IMACN, DIV, ABS, SH, SHLQ, SHRQ, SHA, SHARQ, ROR, RORQ, CMP, CMPQ
	RISC_ALU2, RISC_ALU2, RISC_RN | RISC_RM | RISC_SETF, RISC_WB, RISC_RN | RISC_RM, RISC_RN | RISC_RM | RISC_WB, RISC_ALU1,
	RISC_ALU2, RISC_ALU1, RISC_ALU1, RISC_ALU2, RISC_ALU1, RISC_ALU2, RISC_ALU1, RISC_RN | RISC_RM | RISC_SETF,
	RISC_RN | RISC_SETF,
	// 32: SAT8 or SUBQMOD, SAT16 or SAT16S, MOVE, MOVEQ, MOVETA, MOVEFA, MOVEI, LOADB, LOADW, LOAD, LOADP or SAT32S,
	// LOAD (R14+n), LOAD (R15+n), STOREB, STOREW, STORE
	RISC_ALU1, RISC_ALU1, RISC_RM | RISC_WB, RISC_WB, RISC_RM, RISC_WB, RISC_WB, RISC_RM | RISC_LD | RISC_MEM,
	RISC_RM | RISC_LD | RISC_MEM, RISC_RM | RISC_LD | RISC_MEM, RISC_DSP ? RISC_ALU1 : RISC_RM | RISC_LD | RISC_MEM,
	RISC_R14 | RISC_LD | RISC_MEM, RISC_R15 | RISC_LD | RISC_MEM, RISC_RN | RISC_RM | RISC_MEM, RISC_RN | RISC_RM | RISC_MEM,
	RISC_RN | RISC_RM | RISC_MEM,
	// 48: STOREP or MIRROR, STORE (R14+n), STORE (R15+n), MOVE PC, JUMP, JR, MMULT, MTOI, NORMI, NOP,
	// LOAD (R14+Rm), LOAD (R15+Rm), STORE (R14+Rm), STORE (R15+Rm), SAT24, PACK or ADDQMOD
	RISC_DSP ? RISC_ALU1 : RISC_RN | RISC_RM | RISC_MEM, RISC_RN | RISC_R14 | RISC_MEM, RISC_RN | RISC_R15 | RISC_MEM, RISC_WB,
	RISC_RM | RISC_JMP, RISC_JMP, RISC_WB | RISC_SETF, RISC_RM | RISC_WB | RISC_SETF, RISC_RM | RISC_WB | RISC_SETF, 0,
	RISC_RM | RISC_R14 | RISC_LD | RISC_MEM, RISC_RM | RISC_R15 | RISC_LD | RISC_MEM, RISC_RN | RISC_RM | RISC_R14 | RISC_MEM,
	RISC_RN | RISC_RM | RISC_R15 | RISC_MEM, RISC_ALU1, RISC_DSP ? RISC_ALU1 : RISC_RN | RISC_WB,
};
// What an instruction leaves for the next: the register it writes back + 1, the one it loads + 1 (at
// bit 8), whether it set the flags, whether it was a load or store.
enum { RISC_PEND_FLAGS = 1 << 16, RISC_PEND_MEM = 1 << 17 };
static inline u32 RISC_NAME(Pend)(u32 op) {
	u32 const uses = RISC_NAME(Uses)[op >> 10], n = (op & 31) + 1;
	return (uses & RISC_WB ? n : 0) | (uses & RISC_LD ? n << 8 : 0) | (uses & RISC_SETF ? RISC_PEND_FLAGS : 0) |
		(uses & RISC_MEM ? RISC_PEND_MEM : 0);
}
// The ticks op waits after the instruction that left pend: two for a register being loaded; one for a
// register being written back, or for the write-back taking a port when op reads two registers
// (neither the one written); one for flags just set, used by a conditional jump, ADDC or SUBC; one for
// a load or store after a load or store.
static inline u32 RISC_NAME(Stall)(u32 pend, u32 op) {
	if (!pend) {
		return 0;
	}
	u32 const uses = RISC_NAME(Uses)[op >> 10], n = (op & 31) + 1, m = (op >> 5 & 31) + 1;
	u32 const ld = pend >> 8 & 63, wb = pend & 63;
	bool const readN = uses & RISC_RN, readM = uses & RISC_RM, read14 = uses & RISC_R14, read15 = uses & RISC_R15;
	if (ld && ((readN && ld == n) || (readM && ld == m) || (read14 && ld == 15) || (read15 && ld == 16))) {
		return 2;
	}
	if (wb && ((readN && wb == n) || (readM && wb == m) || (read14 && wb == 15) || (read15 && wb == 16) ||
				  readN + readM + read14 + read15 >= 2)) {
		return 1;
	}
	if ((pend & RISC_PEND_FLAGS) && ((uses & RISC_USEF) || ((uses & RISC_JMP) && (op & 31)))) {
		return 1;
	}
	return (pend & RISC_PEND_MEM) && (uses & RISC_MEM) ? 1 : 0;
}
// An instruction begun: its wait in the pipeline, and what it leaves for the next.
static inline void RISC_NAME(Issue)(u32 op) {
	CHIP.clock += RISC_NAME(Stall)(CHIP.pend, op);
	CHIP.pend = RISC_NAME(Pend)(op);
}

#define REG(n) CHIP.r[CHIP.bank + (n)]
#define ALT(n) CHIP.r[(CHIP.bank ^ 32) + (n)]
#define RAM_INDEX(a) ((((a) - RISC_RAM_BASE) & (RISC_RAM_SIZE - 1)) >> 2)

// Changes made to the processor from outside it, counted: a read or write from the bus outside (its
// RAM's held words, its registers) or an interrupt. Between two of its turns nothing else changes it,
// so a count that hasn't moved says it is as the last turn left it (WaitTurn).
static u32 RISC_NAME(Touched);

#if defined(RISC_JIT) && (defined(__aarch64__) || defined(__x86_64__) || (defined(__arm__) && __ARM_ARCH >= 7))
#define RISC_HAS_JIT 1
// Exit was set only by a store over code, so compiled code leaves in the middle of a block for it. Which
// longs are marked depends on what has been compiled so far, so Fast goes on from there to where the
// block would have ended, taking no interrupt and not ending the turn on the way (Run).
static bool RISC_NAME(CodeStored);
static u32 RISC_NAME(CodeStoredBy);  // the instruction after that store
static bool RISC_NAME(JitDirty);
#else
#define RISC_HAS_JIT 0
#endif
// Which longs of the RAM compiled code was made from, or an instruction or a loop worked out from
// (riscplain.inc): a write to one drops all the compiled code, or what was worked out from it.
enum { CODE_JIT = 1, CODE_PLAIN = 2 };
static u8 RISC_NAME(Code)[RISC_RAM_SIZE >> 2];
static void RISC_NAME(PlainForget)(u32 i);
// Chosen, or for tests: an instruction at a time whatever else could be done (Interpret), or the interpreter's
// faster loop even where the recompiler could run (Plain).
static bool RISC_NAME(Interpreted), RISC_NAME(PlainAsked);
// Set by a store that the code running can't go on past as if nothing happened: its own flags or
// control register written, or code it was compiled from.
static u32 RISC_NAME(Exit);
// Set by a load from anywhere but RAM (the main RAM or the chip's own): what it reads may change with
// time or be changed by the reading.
static u32 RISC_NAME(Outside);
// The same for the main RAM too, and apart from the rest, whether the blitter is done (riscplain.inc).
enum { STRAYED_FAR = 1, STRAYED_BLITTER = 2 };
static u32 RISC_NAME(Strayed);
#if RISC_HAS_JIT
// While a wait's round is run by the interpreter to be noted (riscjit.inc, Probe): every place in
// RAM it loads from, with the size and what it held. A load from anywhere else, a matrix multiply
// (which reads the RAM itself) or more than WAIT_READS places, and the round can't be noted.
enum { WAIT_READS = 16 };
struct RISC_NAME(WaitRead) {
	u32 at, size, value;
};
static bool RISC_NAME(Noting), RISC_NAME(NoteFailed);
static u32 RISC_NAME(WaitReads);
static struct RISC_NAME(WaitRead) RISC_NAME(WaitRead)[WAIT_READS];
#endif

// ---- Registers

static void RISC_NAME(Commit)(void) {
	u32 const v = CHIP.fwValue;
	CHIP.fw = 0;
	CHIP.fz = v & 1;
	CHIP.fc = v >> 1 & 1;
	CHIP.fn = v >> 2 & 1;
	// The interrupt mask can be cleared by a write but not set: writing a 1 to it has no effect (the manual).
	u32 const mask = CHIP.flags & v & RISC_IMASK;
	CHIP.flags = (v & (0x1f0 | RISC_REGPAGE | RISC_DMAEN | (RISC_DSP ? 1u << 16 : 0))) | mask;
	// The clear bits: 9 to 13 for interrupts 0 to 4, 17 for the DSP's interrupt 5.
	CHIP.latch &= ~(v >> 9 & 0x1f);
	if (RISC_DSP && (v & 1u << 17)) {
		CHIP.latch &= ~0x20u;
	}
	// The interrupt mask puts bank 0 in use whatever REGPAGE says.
	CHIP.bank = (v & RISC_REGPAGE) && !mask ? 32 : 0;
}

u32 RISC_NAME(RegRead)(u32 reg) {
	switch (reg) {
	case RISC_FLAGS: return CHIP.fz | CHIP.fc << 1 | CHIP.fn << 2 | CHIP.flags;
	case RISC_MTXC: return CHIP.mtxc;
	case RISC_MTXA: return CHIP.mtxa;
	case RISC_END: return CHIP.end;
	case RISC_PC: return CHIP.pc;
	case RISC_CTRL: return CHIP.go | CHIP.single << 3 | (CHIP.latch & 0x1f) << 6 | 2u << 12 | (RISC_DSP ? (CHIP.latch & 0x20) << 11 : 0);
	case RISC_HIDATA: return CHIP.hidata;
	case RISC_REMAIN: return CHIP.remain;
	case RISC_MACHI: return RISC_DSP ? (u32) (CHIP.acc >> 32) & 0xff : 0;
	default: return 0;
	}
}

// self: the processor's own store (its flags then change an instruction late).
void RISC_NAME(RegWrite)(u32 reg, u32 v, bool self) {
	switch (reg) {
	case RISC_FLAGS:
		CHIP.fwValue = v;
		if (self) {
			CHIP.fw = 1;
			RISC_NAME(Exit) = 1;
		} else {
			RISC_NAME(Commit)();
		}
		break;
	case RISC_MTXC: CHIP.mtxc = v & 0x1f; break;
	case RISC_MTXA: CHIP.mtxa = v & 0xffc; break;
	case RISC_END: CHIP.end = v; break;
	case RISC_PC: CHIP.pc = v & ~1u; RISC_NAME(Exit) = 1; break;
	case RISC_CTRL:
		CHIP.go = v & 1;
		if (v & 2) {
			RISC_NAME(CpuInt)();
		}
		// Interrupt 0 forced is a request like any other source's, kept only while interrupt 0 is enabled
		// (RISC_NAME(Interrupt)): cartridges force it on a stopped processor to shut down whatever program
		// may be running, then start one that has interrupt 0 enabled and must not get it.
		if ((v & 4) && (CHIP.flags >> 4 & 1)) {
			CHIP.latch |= 1;
		}
		CHIP.single = v >> 3 & 1;
		if (CHIP.single && (v & 0x10)) {
			CHIP.stepOnce = 1;
		}
		RISC_NAME(Exit) = 1;
		break;
	case RISC_HIDATA: CHIP.hidata = v; break;
	case RISC_REMAIN: CHIP.divctrl = v; break;
	default: break;
	}
}

u32 RISC_NAME(RamRead)(u32 a) {
	return RISC_RAM[RAM_INDEX(a)];
}

void RISC_NAME(RamWrite)(u32 a, u32 v) {
	u32 const i = RAM_INDEX(a);
	u32 const was = RISC_RAM[i];
	RISC_RAM[i] = v;
	if (UNLIKELY(RISC_NAME(Code)[i])) {
		// (The same number again changes nothing worked out: programs keep numbers right after their code.)
		if (RISC_NAME(Code)[i] == CODE_PLAIN && was == v) {
			return;
		}
#if RISC_HAS_JIT
		if (RISC_NAME(Code)[i] & CODE_JIT) {
			RISC_NAME(JitDirty) = true;
			RISC_NAME(CodeStored) = !RISC_NAME(Exit);
			RISC_NAME(CodeStoredBy) = CHIP.pc;
		}
#endif
		if (RISC_NAME(Code)[i] & CODE_PLAIN) {
			RISC_NAME(PlainForget)(i);
		}
		RISC_NAME(Exit) = 1;
	}
}

// The RAM from the bus outside, which is sixteen bits wide: the manual has every transfer made as a
// pair, the low address then the high. A word written at the low address is held, whatever long it
// is in, and a word written at the high address puts a whole long into the RAM with the held word
// above it, so the processor never sees half of one (docs/OPEN-QUESTIONS.md, 32). A read's first
// word brings the second with it; a second word read with no first before it at the same long reads
// the RAM as it stands.
static u16 RISC_NAME(RamBusRead16)(u32 a) {
	u32 const at = a & 0xfffffc;
	if (!(a & 2)) {
		CHIP.busRead = RISC_NAME(RamRead)(a);
		CHIP.busReadAt = at;
		return (u16) (CHIP.busRead >> 16);
	}
	if (CHIP.busReadAt == at) {
		CHIP.busReadAt = 0;
		return (u16) CHIP.busRead;
	}
	return (u16) RISC_NAME(RamRead)(a);
}

static void RISC_NAME(RamBusWrite16)(u32 a, u16 v, u16 mask) {
	u32 const at = a & 0xfffffc;
	u32 const now = RISC_NAME(RamRead)(a);
	if (!(a & 2)) {
		// A byte goes in beside the other byte of a word already held for the same long, or else
		// beside the RAM's.
		u32 const high = CHIP.busHoldAt == at ? CHIP.busHold : now >> 16;
		CHIP.busHold = (high & ~(u32) mask) | (v & mask);
		CHIP.busHoldAt = at;
		return;
	}
	CHIP.busHoldAt = 0;
	RISC_NAME(RamWrite)(a, CHIP.busHold << 16 | (now & 0xffff & ~(u32) mask) | (v & mask));
}

// An interrupt asked for by one of the chip's sources. One that comes while that interrupt isn't
// enabled isn't kept, as Tom's and Jerry's own latches keep only enabled sources: the netlist's latch
// takes the request ANDed with its enable, whether the processor is running or not (INTER-UA.NET).
// Programs enable an interrupt before the registers its handler works with are set up: a sound
// program several cartridges share enables the serial interrupt in its first instructions, after the
// serial port has been interrupting all the while it was being loaded, and a cartridge's sound program
// enables a timer's while its main code is still in bank 0, the handler's, with that timer having run
// all along. With such an interrupt waiting, the first goes wrong (open question 16).
void RISC_NAME(Interrupt)(u32 n) {
	u32 enabled = CHIP.flags >> 4 & 0x1f;
	if (RISC_DSP) {
		enabled |= CHIP.flags >> 11 & 0x20;
	}
	if (!(enabled >> n & 1)) {
		return;
	}
	RISC_NAME(Touched)++;
	CHIP.latch |= 1u << n;
	// Compiled code stops after the store that brought this about, as the interpreter would look.
	RISC_NAME(Exit) = 1;
}

// ---- Memory

static inline bool RISC_NAME(InRam)(u32 a) {
	return a - RISC_RAM_BASE < RISC_RAM_SIZE;
}

// The address goes out as its low 24 bits, and the chip's own space is told from those (the netlist
// notes): a program may reach its own registers with the top bits set.
// The bus taken from whoever has it (jagCpuBus): the 68000's cycle under way waited for, and, if the
// 68000 has had the bus since this processor last did, the bus handed over and the 68000 losing time
// to it. The DSP's handing over, and its sixteen-bit transfers (a long in two), cost only after a
// cycle of the 68000's to the cartridge (docs/OPEN-QUESTIONS.md, 11); the graphics processor's always.
// First, the other RISC processor's time on the bus waited for (jagRiscBus); this one's is noted when
// its access is done (Held), from Asked.
static u64 RISC_NAME(Asked);
static inline u32 RISC_NAME(TakeBus)(u32 size) {
	u32 const transfers = RISC_DSP ? (size == 2 ? 2 : 1) * RISC_T_TRANSFER : 0;
	u32 other = jagRiscBus(RISC_DSP, CHIP.clock);
	// The bus handed over from the other RISC processor, if it has had it since this one did.
	u32 const on = jag.riscBusCount[!RISC_DSP];
	if (on && jag.riscBusTo[!RISC_DSP][(on - 1) % JAG_RISC_LOG] > CHIP.busSince) {
		other += RISC_T_RISC_HAND;
	}
	RISC_NAME(Asked) = CHIP.clock + other;
	return other + jagCpuBus(RISC_DSP, CHIP.clock + other, &CHIP.busSince, RISC_DSP ? 0 : RISC_T_HAND,
		RISC_DSP ? RISC_T_HAND : 0, transfers, RISC_T_CHARGE);
}

static inline void RISC_NAME(Held)(void) {
	CHIP.busSince = CHIP.clock;
	jagRiscHeld(RISC_DSP, RISC_NAME(Asked), CHIP.clock);
}

// The DSP reaches Jerry's registers outside its own space (the timers, the joysticks, the serial port)
// over the bus as well, and waits for the object processor's time on the line as it does for the RAM: a
// console's probe has its reads of a timer late by up to that time, and the sound interrupt's
// spacing, timed by them, spread by it (docs/OPEN-QUESTIONS.md, 56).
static inline u32 RISC_NAME(OpWait)(u32 a) {
	return RISC_DSP && a - 0xf10000 < 0xa000 ? tomOpWait(CHIP.clock) : 0;
}

static NOINLINE u32 RISC_NAME(LoadOut)(u32 a, u32 size) {
	a &= 0xffffff;
	RISC_NAME(Strayed) |= !RISC_DSP && (a & ~0x8003u) == 0xf02238 ? STRAYED_BLITTER : STRAYED_FAR;
#if RISC_HAS_JIT
	// A wait's round gone round without being kept (riscjit.inc, Probe) reads nothing but the chip's own
	// RAM: how long a read over the bus takes depends on what else is on it, so no two rounds need be alike.
	if (UNLIKELY(RISC_NAME(Noting))) {
		RISC_NAME(Outside) = 1;
		return 0;
	}
#endif
	if (RISC_NAME(IsLocal)(a)) {
		RISC_NAME(Outside) = 1;
		return RISC_NAME(LocalRead)(a & ~3u);
	}
	CHIP.clock += RISC_NAME(TakeBus)(size) + RISC_T_EXT_LOAD - RISC_T_LOAD;
	if (a >= 0x800000) {
		RISC_NAME(Outside) = 1;
		CHIP.clock += RISC_NAME(OpWait)(a);
	} else {
		CHIP.clock += jagRamTurn(CHIP.clock, a);
	}
	RISC_NAME(Held)();
	// A long's address leaves out its low two bits, as a word's leaves out its low bit
	// (docs/OPEN-QUESTIONS.md, 30).
	return size == 0 ? RISC_EXT_READ8(a) : size == 1 ? RISC_EXT_READ16(a) : RISC_EXT_READ32(a & ~3u);
}

static NOINLINE void RISC_NAME(StoreOut)(u32 a, u32 v, u32 size) {
	a &= 0xffffff;
	if (RISC_NAME(IsLocal)(a)) {
		RISC_NAME(LocalWrite)(a & ~3u, v);
		return;
	}
	CHIP.clock += RISC_NAME(TakeBus)(size) + RISC_T_EXT_STORE - RISC_T_STORE;
	if (a < 0x800000) {
		CHIP.clock += jagRamTurn(CHIP.clock, a);
	} else {
		CHIP.clock += RISC_NAME(OpWait)(a);
	}
	RISC_NAME(Held)();
	if (size == 0) {
		RISC_EXT_WRITE8(a, (u8) v);
	} else if (size == 1) {
		RISC_EXT_WRITE16(a, (u16) v);
	} else {
		RISC_EXT_WRITE32(a & ~3u, v);
	}
}

#if RISC_HAS_JIT
// What a load from RAM reads now, without its time: the main RAM's or the chip's own.
static u32 RISC_NAME(ReadAgain)(u32 a, u32 size) {
	if (RISC_NAME(InRam)(a)) {
		return RISC_RAM[RAM_INDEX(a)];
	}
	return size == 0 ? RISC_EXT_READ8(a) : size == 1 ? RISC_EXT_READ16(a) : RISC_EXT_READ32(a & ~3u);
}

static NOINLINE void RISC_NAME(Note)(u32 a, u32 size, u32 v) {
	if (!RISC_NAME(InRam)(a) && a >= 0x800000) {
		RISC_NAME(NoteFailed) = true;
		return;
	}
	for (u32 i = 0; i < RISC_NAME(WaitReads); i++) {
		if (RISC_NAME(WaitRead)[i].at == a && RISC_NAME(WaitRead)[i].size == size) {
			return;
		}
	}
	if (RISC_NAME(WaitReads) == WAIT_READS) {
		RISC_NAME(NoteFailed) = true;
		return;
	}
	RISC_NAME(WaitRead)[RISC_NAME(WaitReads)++] = (struct RISC_NAME(WaitRead)) { a, size, v };
}
#endif

// size: 0 a byte, 1 a word, 2 a long. In the chip's own space every access is a long.
static inline u32 RISC_NAME(Load)(u32 a, u32 size) {
	u32 const v = LIKELY(RISC_NAME(InRam)(a)) ? RISC_RAM[RAM_INDEX(a)] : RISC_NAME(LoadOut)(a, size);
#if RISC_HAS_JIT
	if (UNLIKELY(RISC_NAME(Noting))) {
		RISC_NAME(Note)(a, size, v);
	}
#endif
	return v;
}

static inline void RISC_NAME(Store)(u32 a, u32 v, u32 size) {
	if (LIKELY(RISC_NAME(InRam)(a))) {
		RISC_NAME(RamWrite)(a, v);
		return;
	}
	RISC_NAME(StoreOut)(a, v, size);
}

static inline u32 RISC_NAME(Fetch)(u32 pc) {
	if (LIKELY(RISC_NAME(InRam)(pc))) {
		return RISC_RAM[RAM_INDEX(pc)] >> (pc & 2 ? 0 : 16) & 0xffff;
	}
	return RISC_EXT_READ16(pc);
}

// ---- Instructions

static inline void RISC_NAME(ZN)(u32 v) {
	CHIP.fz = v == 0;
	CHIP.fn = v >> 31;
}

static inline bool RISC_NAME(Condition)(u32 cc) {
	u32 const flag = cc & 16 ? CHIP.fn : CHIP.fc;
	return !((cc & 1 && CHIP.fz) || (cc & 2 && !CHIP.fz) || (cc & 4 && flag) || (cc & 8 && !flag));
}

// The divider: unsigned, 32 bits by 32, or with the offset bit a 16.16 dividend. It doesn't restore: its
// working value is 33 bits (the remainder register and a sign), the divisor taken from it or added to
// it by that sign, a quotient bit a step. So the remainder register is left a divisor short when the
// last step went under, and a zero divisor isn't special (every step goes over).
static void RISC_NAME(Divide)(u32 n) {
	u32 const divisor = REG(n >> 5 & 31), dividend = REG(n & 31);
	u32 quotient, remainder;
	if (divisor && !(CHIP.divctrl & 1)) {
		quotient = dividend / divisor;
		remainder = dividend % divisor;
		if (!(quotient & 1)) {
			remainder -= divisor;
		}
	} else if (divisor && (CHIP.divctrl & 1) && dividend >> 16 < divisor) {
		u64 const wide = (u64) dividend << 16;
		quotient = (u32) (wide / divisor);
		remainder = (u32) (wide % divisor);
		if (!(quotient & 1)) {
			remainder -= divisor;
		}
	} else {
		// A quotient that doesn't fit, or a zero divisor: the steps themselves.
		u32 high = CHIP.divctrl & 1 ? dividend >> 16 : 0;
		u32 low = CHIP.divctrl & 1 ? dividend << 16 : dividend;
		bool negative = false;
		for (int i = 0; i < 32; i++) {
			u64 work = ((u64) high << 1 | low >> 31) & 0x1ffffffffu;
			work = (negative ? work + divisor : work - divisor) & 0x1ffffffffu;
			negative = work >> 32 & 1;
			high = (u32) work;
			low = low << 1 | !negative;
		}
		quotient = low;
		remainder = high;
	}
	REG(n & 31) = quotient;
	CHIP.remain = remainder;
}

// The matrix multiply: the row's elements are packed two to a register in bank 1 from Rm on (the low
// half first), the column's are longs in the low 4K of local RAM. The address counter is left where
// the last coefficient moved it.
static void RISC_NAME(Mmult)(u32 op) {
	u32 const count = CHIP.mtxc & 15, from = op >> 5 & 31;
	u32 address = CHIP.mtxa;
	i64 sum = 0;
	for (u32 i = 0; i < count; i++) {
		u32 const packed = CHIP.r[32 + ((from + (i >> 1)) & 31)];
		i16 const a = (i16) (i & 1 ? packed >> 16 : packed);
		i16 const b = (i16) RISC_RAM[address >> 2 & 0x3ff];
#if RISC_HAS_JIT
		RISC_NAME(NoteFailed) |= RISC_NAME(Noting);
#endif
		sum += (i32) a * b;
		address = (address + (CHIP.mtxc & 0x10 ? 4 * count : 4)) & 0xffc;
	}
	CHIP.mtxa = address;
	u32 const res = (u32) sum;
	REG(op & 31) = res;
	RISC_NAME(ZN)(res);
	if (RISC_DSP) {
		CHIP.acc = sum;
	}
	CHIP.clock += 2 * count + 1;
}

#if RISC_DSP
static inline i64 RISC_NAME(Acc40)(i64 v) {
	return (i64) ((u64) v << 24) >> 24;
}
#endif

// One instruction other than a jump, with the PC already past it.
void RISC_NAME(Exec)(u32 op) {
	u32 const n = op & 31, m = op >> 5 & 31, quick = m ? m : 32;
	u32 d = REG(n), s, res;
	CHIP.mac = 0;
	CHIP.clock += RISC_T_WRITE;
	switch (op >> 10) {
	case 0:  // ADD
		s = REG(m);
		res = d + s;
		REG(n) = res;
		CHIP.fc = res < d;
		RISC_NAME(ZN)(res);
		break;
	case 1: {  // ADDC
		u64 const sum = (u64) d + REG(m) + CHIP.fc;
		res = (u32) sum;
		REG(n) = res;
		CHIP.fc = (u32) (sum >> 32);
		RISC_NAME(ZN)(res);
		break;
	}
	case 2:  // ADDQ
		res = d + quick;
		REG(n) = res;
		CHIP.fc = res < d;
		RISC_NAME(ZN)(res);
		break;
	case 3:  // ADDQT
		REG(n) = d + quick;
		break;
	case 4:  // SUB
		s = REG(m);
		res = d - s;
		REG(n) = res;
		CHIP.fc = s > d;
		RISC_NAME(ZN)(res);
		break;
	case 5: {  // SUBC
		u64 const take = (u64) REG(m) + CHIP.fc;
		res = (u32) (d - take);
		REG(n) = res;
		CHIP.fc = take > d;
		RISC_NAME(ZN)(res);
		break;
	}
	case 6:  // SUBQ
		res = d - quick;
		REG(n) = res;
		CHIP.fc = quick > d;
		RISC_NAME(ZN)(res);
		break;
	case 7:  // SUBQT
		REG(n) = d - quick;
		break;
	case 8:  // NEG
		res = 0u - d;
		REG(n) = res;
		CHIP.fc = d != 0;
		RISC_NAME(ZN)(res);
		break;
	case 9:  // AND
		res = d & REG(m);
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 10:  // OR
		res = d | REG(m);
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 11:  // XOR
		res = d ^ REG(m);
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 12:  // NOT
		res = ~d;
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 13:  // BTST
		CHIP.fz = !(d >> m & 1);
		CHIP.clock -= RISC_T_WRITE - RISC_T_PLAIN;
		break;
	case 14:  // BSET
		res = d | 1u << m;
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 15:  // BCLR
		res = d & ~(1u << m);
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 16:  // MULT
		res = (u32) (u16) REG(m) * (u16) d;
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 17:  // IMULT
		res = (u32) ((i32) (i16) REG(m) * (i16) d);
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 18:  // IMULTN: the product to the accumulator
		res = (u32) ((i32) (i16) REG(m) * (i16) d);
		CHIP.acc = (i32) res;
		RISC_NAME(ZN)(res);
		CHIP.mac = 1;
		CHIP.clock -= RISC_T_WRITE - RISC_T_PLAIN;
		break;
	case 19:  // RESMAC
		REG(n) = (u32) CHIP.acc;
		break;
	case 20:  // IMACN
		CHIP.acc += (i32) (i16) REG(m) * (i16) d;
#if RISC_DSP
		CHIP.acc = RISC_NAME(Acc40)(CHIP.acc);
#endif
		CHIP.mac = 1;
		CHIP.clock -= RISC_T_WRITE - RISC_T_PLAIN;
		break;
	case 21:  // DIV
		RISC_NAME(Divide)(op);
		CHIP.clock += RISC_T_DIV - RISC_T_WRITE;
		break;
	case 22:  // ABS
		CHIP.fc = d >> 31;
		res = CHIP.fc ? 0u - d : d;
		REG(n) = res;
		CHIP.fz = res == 0;
		CHIP.fn = 0;
		break;
	case 23:    // SH: right for a positive count, left for a negative one
	case 26: {  // SHA: the same, an arithmetic shift to the right
		i32 const count = (i32) REG(m);
		if (count < 0) {
			res = count <= -32 ? 0 : d << -count;
			CHIP.fc = d >> 31;
		} else if (op >> 10 == 23) {
			res = count >= 32 ? 0 : d >> count;
			CHIP.fc = d & 1;
		} else {
			res = (u32) ((i32) d >> (count >= 32 ? 31 : count));
			CHIP.fc = d & 1;
		}
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	}
	case 24:  // SHLQ: the field holds 32 less the count
		res = d << (32 - quick);
		REG(n) = res;
		CHIP.fc = d >> 31;
		RISC_NAME(ZN)(res);
		break;
	case 25:  // SHRQ
		res = quick == 32 ? 0 : d >> quick;
		REG(n) = res;
		CHIP.fc = d & 1;
		RISC_NAME(ZN)(res);
		break;
	case 27:  // SHARQ
		res = (u32) ((i32) d >> (quick == 32 ? 31 : quick));
		REG(n) = res;
		CHIP.fc = d & 1;
		RISC_NAME(ZN)(res);
		break;
	case 28:    // ROR
	case 29: {  // RORQ
		u32 const count = (op >> 10 == 28 ? REG(m) : quick) & 31;
		res = count ? d >> count | d << (32 - count) : d;
		REG(n) = res;
		CHIP.fc = d >> 31;
		RISC_NAME(ZN)(res);
		break;
	}
	case 30:  // CMP
		s = REG(m);
		res = d - s;
		CHIP.fc = s > d;
		RISC_NAME(ZN)(res);
		CHIP.clock -= RISC_T_WRITE - RISC_T_PLAIN;
		break;
	case 31:  // CMPQ: the number is signed, -16 to 15
		s = (u32) ((i32) (m << 27) >> 27);
		res = d - s;
		CHIP.fc = s > d;
		RISC_NAME(ZN)(res);
		CHIP.clock -= RISC_T_WRITE - RISC_T_PLAIN;
		break;
	case 32:
#if RISC_DSP
		// SUBQMOD: the bits the modulo register has set keep their value
		res = d - quick;
		CHIP.fc = quick > d;
		res = (res & ~CHIP.hidata) | (d & CHIP.hidata);
#else
		// SAT8
		res = (i32) d < 0 ? 0 : d > 0xff ? 0xff : d;
#endif
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 33:
#if RISC_DSP
		// SAT16S
		res = (i32) d < -32768 ? (u32) -32768 : (i32) d > 32767 ? 32767 : d;
#else
		// SAT16
		res = (i32) d < 0 ? 0 : d > 0xffff ? 0xffff : d;
#endif
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 34:  // MOVE
		REG(n) = REG(m);
		break;
	case 35:  // MOVEQ
		REG(n) = m;
		break;
	case 36:  // MOVETA
		ALT(n) = REG(m);
		break;
	case 37:  // MOVEFA
		REG(n) = ALT(m);
		break;
	case 38: {  // MOVEI: the low word comes first
		u32 const low = RISC_NAME(Fetch)(CHIP.pc);
		REG(n) = low | RISC_NAME(Fetch)(CHIP.pc + 2) << 16;
		CHIP.pc += 4;
		CHIP.clock += RISC_T_MOVEI - RISC_T_WRITE;
		break;
	}
	case 39:  // LOADB
		CHIP.clock += RISC_T_LOAD - RISC_T_WRITE;
		REG(n) = RISC_NAME(Load)(REG(m), 0);
		break;
	case 40:  // LOADW
		CHIP.clock += RISC_T_LOAD - RISC_T_WRITE;
		REG(n) = RISC_NAME(Load)(REG(m), 1);
		break;
	case 41:  // LOAD
		CHIP.clock += RISC_T_LOAD - RISC_T_WRITE;
		REG(n) = RISC_NAME(Load)(REG(m), 2);
		break;
	case 42:
#if RISC_DSP
		// SAT32S: the accumulator's 40 bits brought within 32
		res = CHIP.acc < INT32_MIN ? 0x80000000u : CHIP.acc > INT32_MAX ? 0x7fffffffu : d;
		REG(n) = res;
		RISC_NAME(ZN)(res);
#else
		// LOADP: a phrase, its high long to the high data register
		CHIP.clock += RISC_T_LOAD - RISC_T_WRITE;
		s = REG(m);
		CHIP.hidata = RISC_NAME(Load)(s, 2);
		REG(n) = RISC_NAME(Load)(s + 4, 2);
#endif
		break;
	case 43:  // LOAD (R14+n)
		CHIP.clock += RISC_T_LOAD + 2 - RISC_T_WRITE;
		REG(n) = RISC_NAME(Load)(REG(14) + 4 * quick, 2);
		break;
	case 44:  // LOAD (R15+n)
		CHIP.clock += RISC_T_LOAD + 2 - RISC_T_WRITE;
		REG(n) = RISC_NAME(Load)(REG(15) + 4 * quick, 2);
		break;
	case 45:  // STOREB
		CHIP.clock += RISC_T_STORE - RISC_T_WRITE;
		RISC_NAME(Store)(REG(m), d, 0);
		break;
	case 46:  // STOREW
		CHIP.clock += RISC_T_STORE - RISC_T_WRITE;
		RISC_NAME(Store)(REG(m), d, 1);
		break;
	case 47:  // STORE
		CHIP.clock += RISC_T_STORE - RISC_T_WRITE;
		RISC_NAME(Store)(REG(m), d, 2);
		break;
	case 48:
#if RISC_DSP
		// MIRROR: the bits end for end
		res = d;
		res = (res & 0x55555555) << 1 | (res >> 1 & 0x55555555);
		res = (res & 0x33333333) << 2 | (res >> 2 & 0x33333333);
		res = (res & 0x0f0f0f0f) << 4 | (res >> 4 & 0x0f0f0f0f);
		res = (res & 0x00ff00ff) << 8 | (res >> 8 & 0x00ff00ff);
		res = res << 16 | res >> 16;
		REG(n) = res;
		RISC_NAME(ZN)(res);
#else
		// STOREP
		CHIP.clock += RISC_T_STORE - RISC_T_WRITE;
		s = REG(m);
		RISC_NAME(Store)(s, CHIP.hidata, 2);
		RISC_NAME(Store)(s + 4, d, 2);
#endif
		break;
	case 49:  // STORE (R14+n)
		CHIP.clock += RISC_T_STORE + 1 - RISC_T_WRITE;
		RISC_NAME(Store)(REG(14) + 4 * quick, d, 2);
		break;
	case 50:  // STORE (R15+n)
		CHIP.clock += RISC_T_STORE + 1 - RISC_T_WRITE;
		RISC_NAME(Store)(REG(15) + 4 * quick, d, 2);
		break;
	case 51:  // MOVE PC: this instruction's own address
		REG(n) = CHIP.pc - 2;
		break;
	case 54:  // MMULT
		RISC_NAME(Mmult)(op);
		break;
	case 55:  // MTOI
		// The mantissa with its top bit (bit 23, which an IEEE single leaves unstored), negated when
		// the sign is set: a program's own floating-point add takes it so (docs/OPEN-QUESTIONS.md, 31).
		s = REG(m);
		res = 0x00800000 | (s & 0x007fffff);
		if (s & 0x80000000) {
			res = 0 - res;
		}
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 56:  // NORMI
		// How far right the value goes to bring its top bit to bit 23, an IEEE single's hidden bit
		// (the manual). Programs' own conversions to floating point take it so.
		s = REG(m);
		res = 0;
		if (s) {
			while (!(s & 0xff800000)) {
				s <<= 1;
				res--;
			}
			while (s & 0xff000000) {
				s >>= 1;
				res++;
			}
		}
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
	case 58:  // LOAD (R14+Rm)
		CHIP.clock += RISC_T_LOAD + 2 - RISC_T_WRITE;
		REG(n) = RISC_NAME(Load)(REG(14) + REG(m), 2);
		break;
	case 59:  // LOAD (R15+Rm)
		CHIP.clock += RISC_T_LOAD + 2 - RISC_T_WRITE;
		REG(n) = RISC_NAME(Load)(REG(15) + REG(m), 2);
		break;
	case 60:  // STORE (R14+Rm)
		CHIP.clock += RISC_T_STORE + 1 - RISC_T_WRITE;
		RISC_NAME(Store)(REG(14) + REG(m), d, 2);
		break;
	case 61:  // STORE (R15+Rm)
		CHIP.clock += RISC_T_STORE + 1 - RISC_T_WRITE;
		RISC_NAME(Store)(REG(15) + REG(m), d, 2);
		break;
#if !RISC_DSP
	case 62:  // SAT24
		res = (i32) d < 0 ? 0 : d > 0xffffff ? 0xffffff : d;
		REG(n) = res;
		RISC_NAME(ZN)(res);
		break;
#endif
	case 63:
#if RISC_DSP
		// ADDQMOD
		res = d + quick;
		CHIP.fc = res < d;
		res = (res & ~CHIP.hidata) | (d & CHIP.hidata);
		REG(n) = res;
		RISC_NAME(ZN)(res);
#else
		// PACK and UNPACK: a 16-bit CRY pixel to and from its three fields apart
		REG(n) = m ? (d & 0xf000) << 10 | (d & 0x0f00) << 5 | (d & 0xff) : (d >> 10 & 0xf000) | (d >> 5 & 0x0f00) | (d & 0xff);
#endif
		break;
	default:  // NOP; a jump in another's delay slot, and the DSP's 62, do nothing
		CHIP.clock -= RISC_T_WRITE - RISC_T_PLAIN;
		break;
	}
}

// A jump taken, with the PC past it: the instruction after it done, and then the jump made.
static inline void RISC_NAME(Taken)(u32 op) {
	u32 const code = op >> 10;
	u32 const target = code == 52 ? REG(op >> 5 & 31) & ~1u : CHIP.pc + (u32) (((i32) (op << 22) >> 27) * 2);
	// Flags stored by the instruction before are in force from the delay slot on, and flags
	// stored in the delay slot from the jump's target on.
	if (CHIP.fw == 2) {
		RISC_NAME(Commit)();
	}
	u32 const slot = RISC_NAME(Fetch)(CHIP.pc);
	CHIP.pc += 2;
	RISC_NAME(Issue)(slot);
	RISC_NAME(Exec)(slot);
	if (CHIP.fw) {
		RISC_NAME(Commit)();
	}
	CHIP.pc = target;
	CHIP.clock += code == 52 ? RISC_T_JUMP : RISC_T_JR;
}

// One instruction: a jump goes with the instruction after it, which is done before the jump is made.
static void RISC_NAME(Step)(void) {
	u32 const op = RISC_NAME(Fetch)(CHIP.pc), code = op >> 10;
	CHIP.pc += 2;
	RISC_NAME(Issue)(op);
	if (code == 52 || code == 53) {
		CHIP.mac = 0;
		CHIP.clock += RISC_T_PLAIN;
		if (RISC_NAME(Condition)(op & 31)) {
			RISC_NAME(Taken)(op);
			return;
		}
	} else {
		RISC_NAME(Exec)(op);
	}
	if (CHIP.fw == 2) {
		RISC_NAME(Commit)();
	} else if (CHIP.fw == 1) {
		CHIP.fw = 2;
	}
}

// An interrupt taken: the highest of those latched and enabled. The mask goes on (so bank 0 is in use),
// and R30 is left with the handler's address, as the injected instructions leave it. What goes to the
// stack R31 points at is two less than the address of the next instruction to run: the manual calls it
// the address of the last instruction executed and has the handler add two to it to return. After a
// jump that is two less than the jump's target (a jump and the instruction after it are atomic), which
// is not the address of anything executed, but is what makes the handler's return come out right.
static inline bool RISC_NAME(TakeInterrupt)(void) {
	u32 enabled = CHIP.flags >> 4 & 0x1f;
	if (RISC_DSP) {
		enabled |= CHIP.flags >> 11 & 0x20;
	}
	u32 const waiting = CHIP.latch & enabled;
	if (!waiting || (CHIP.flags & RISC_IMASK) || CHIP.fw || CHIP.mac) {
		return false;
	}
	u32 const which = 31 - (u32) __builtin_clz(waiting);
	CHIP.flags |= RISC_IMASK;
	CHIP.bank = 0;
	CHIP.r[31] -= 4;
	RISC_NAME(Store)(CHIP.r[31], CHIP.pc - 2, 2);
	CHIP.r[30] = RISC_RAM_BASE + which * 16;
	CHIP.pc = CHIP.r[30];
	CHIP.clock += RISC_T_INTERRUPT;
	CHIP.pend = 0;
	return true;
}

static inline bool RISC_NAME(Running)(void) {
	return CHIP.go && (!CHIP.single || CHIP.stepOnce);
}

#if RISC_HAS_JIT
#include "riscjit.inc"
#endif
#include "riscplain.inc"

// Whether the interpreter's faster loop runs it (riscplain.inc): where the recompiler can't.
static inline bool RISC_NAME(PlainOn)(void) {
#if RISC_HAS_JIT
	return (RISC_NAME(JitOff) || RISC_NAME(PlainAsked)) && !RISC_NAME(Interpreted);
#else
	return !RISC_NAME(Interpreted);
#endif
}

// Runs it until its clock reaches until (a little past: instructions aren't split).
void RISC_NAME(Run)(u64 until) {
#if RISC_HAS_JIT
	RISC_NAME(WaitTurn)(until);
	RISC_NAME(HeadsOn) = RISC_NAME(HeadCount) && !RISC_NAME(WaitPassed);
#endif
	if (RISC_NAME(Idle)) {
		RISC_NAME(IdleTurn)(until);
	}
	bool on = false;
	while (CHIP.clock < until || on) {
		if (!RISC_NAME(Running)()) {
			CHIP.clock = until;
			break;
		}
		if (!on) {
			RISC_NAME(TakeInterrupt)();
		}
#if RISC_HAS_JIT
		RISC_NAME(CodeStored) = false;
		// Compiled code doesn't look for interrupts between its instructions, so it isn't run while one
		// is only waiting for the instruction after a multiply to be over. (An interrupt whose stack is
		// CTRL can have stopped it.)
		if (CHIP.go && !CHIP.single && !CHIP.fw && !(CHIP.mac && CHIP.latch) && RISC_NAME(JitRun)(until)) {
			on = RISC_NAME(CodeStored);
			if (UNLIKELY(on)) {
				on = RISC_MODE == MODE_FAST && CHIP.pc == RISC_NAME(CodeStoredBy);
			}
			continue;
		}
		on = false;
#endif
		if (RISC_NAME(PlainOn)() && CHIP.go && !CHIP.single && !CHIP.fw && !(CHIP.mac && CHIP.latch) && RISC_NAME(InRam)(CHIP.pc) &&
			RISC_NAME(PlainRun)(until)) {
			continue;
		}
		// A single step is used up by the instruction it let run, not by one that asked for it.
		bool const stepped = CHIP.single;
		RISC_NAME(Step)();
		if (stepped) {
			CHIP.stepOnce = 0;
		}
	}
#if RISC_HAS_JIT
	RISC_NAME(WaitTurnEnd)();
	if (RISC_MODE == MODE_FAST && !RISC_NAME(PlainOn)()) {
		RISC_NAME(SpanTurnEnd)();
	}
#endif
}

void RISC_NAME(Interpret)(bool on) {
	RISC_NAME(Interpreted) = on;
	RISC_NAME(Flush)();
}

void RISC_NAME(Plain)(bool on) {
	RISC_NAME(PlainAsked) = on;
	RISC_NAME(Flush)();
}

// Compiled code, and what was worked out from the RAM, dropped (a state loaded: it isn't what they
// were made from).
void RISC_NAME(Flush)(void) {
	RISC_NAME(PlainFlush)();
#if RISC_HAS_JIT
	RISC_NAME(JitDirty) = true;
	RISC_NAME(WaitRound) = 0;
#endif
}

void RISC_NAME(Power)(void) {
	memset(&CHIP, 0, sizeof(CHIP));
	RISC_NAME(PlainFlush)();
#if RISC_HAS_JIT
	RISC_NAME(JitDirty) = true;
	RISC_NAME(WaitsForget)();
#endif
}
