/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Fast: the RISC processor's recompiler, included by risc.inc, with the emitter arqSAT's and arqGEN's
// SH-2 recompilers use (AArch64, or its operations as x86-64 code). A block is the instructions in
// local RAM from a PC to the first jump and the instruction after it, done one after another as the
// interpreter does them and costing the same ticks, without what the interpreter looks at between
// instructions: interrupts are taken before a block, never inside one. The common instructions are
// native code; the others are the interpreter's own (Exec). A store that changes what the rest of the
// block would do (the flags or control register, or code a block was made from) ends the block after
// it, and the interpreter runs the instruction that follows a flags store. A block that is only a jump
// to itself is a wait for an interrupt, and is passed over to the end of the turn.

#if defined(__x86_64__)
// x0-x30 (-1: a slot): x0-x2 for calls of C, x9-x12 scratch, x19 the processor, x22 and x25 its two
// register banks, x24 its RAM, x28 and x29 a jump's condition and target.
#define A64X64_MAP { RDI, RSI, RDX, -1, -1, -1, -1, -1, -1, RAX, RCX, R8, R9, -1, -1, -1, -1, -1, -1, RBX, -1, -1, R12, -1, RBP, R13, -1, -1, R14, R15, -1 }
#include "x64a64.h"
#else
#include "a64emit.h"
#endif

enum { JIT_MAX = 48, JIT_CODE = 4 << 20, JIT_EXITS = 3 * JIT_MAX + 4 };

struct RISC_NAME(JitBlock) {
	void (*code)(struct Risc* S);
	bool idle;  // a jump to itself
	bool pure;  // stores nothing: what it changes is the processor's own state
	u8 rest;    // times a wait isn't looked for from here (see JitRunPure)
};

static struct RISC_NAME(JitBlock) RISC_NAME(Blocks)[RISC_RAM_SIZE >> 1];
static a64ins *RISC_NAME(JitCode), *RISC_NAME(JitNext), *RISC_NAME(JitEnd);
static bool RISC_NAME(JitOff);
static bool RISC_NAME(JitFull);  // out of room: everything compiled is dropped

// Dormant blocks, as arqGBA's recompiler has them: every block compiled is set aside with the words it
// was made from, and when the RAM changes under it and the same words come back (programs load one
// piece of code over another again and again) it is revived, not compiled again. At most JIT_VERSIONS
// are set aside for one place (code that writes into itself makes new ones all the time); when the
// room for them or for code runs out, everything starts again.
enum { JIT_DORMANT = 8192, JIT_DORMANT_WORDS = 1 << 19, JIT_VERSIONS = 8 };
struct RISC_NAME(JitDormant) {
	void (*code)(struct Risc* S);
	u32 next;    // the next dormant block made at the same place, + 1 (0: none)
	u32 source;  // where its words are in DormantWords
	u16 words;   // how many, from its first instruction on
	bool idle, pure;
};
static struct RISC_NAME(JitDormant) RISC_NAME(Dormant)[JIT_DORMANT];
static u16 RISC_NAME(DormantWords)[JIT_DORMANT_WORDS];
static u32 RISC_NAME(DormantAt)[RISC_RAM_SIZE >> 1];  // the latest dormant block made at each place, + 1
static u32 RISC_NAME(DormantCount), RISC_NAME(DormantWordCount);

struct RISC_NAME(JitCtx) {
	struct A64 e;
	a64ins* exits[JIT_EXITS];
	unsigned exitCount;
	u32 ticks;  // of the native instructions so far
	bool mac;   // the interpreter's "last was IMULTN or IMACN" may be set
	bool slot;  // the instruction after a jump: the block ends after it whatever it stores
};

#define JX struct RISC_NAME(JitCtx)
#define OFF(field) ((u32) offsetof(struct Risc, field))
enum { XS = 19, XB = 22, XA = 25, XR = 24, XT = 28, XP = 29 };

// The RAM changed under compiled code: no block is in use until it is found or compiled again.
static void RISC_NAME(JitFlush)(void) {
	memset(RISC_NAME(Blocks), 0, sizeof(RISC_NAME(Blocks)));
	memset(RISC_NAME(Code), 0, sizeof(RISC_NAME(Code)));
	if (RISC_NAME(JitFull)) {
		RISC_NAME(JitNext) = RISC_NAME(JitCode);
		memset(RISC_NAME(DormantAt), 0, sizeof(RISC_NAME(DormantAt)));
		RISC_NAME(DormantCount) = RISC_NAME(DormantWordCount) = 0;
		RISC_NAME(JitFull) = false;
	}
	RISC_NAME(JitDirty) = false;
}

// A dormant block made from what the RAM holds at start now, revived as b.
static bool RISC_NAME(JitRevive)(u32 start, struct RISC_NAME(JitBlock)* b) {
	u32 const at = (start - RISC_RAM_BASE) >> 1;
	for (u32 k = RISC_NAME(DormantAt)[at]; k; k = RISC_NAME(Dormant)[k - 1].next) {
		const struct RISC_NAME(JitDormant)* d = &RISC_NAME(Dormant)[k - 1];
		const u16* words = &RISC_NAME(DormantWords)[d->source];
		u32 w = 0;
		while (w < d->words && RISC_NAME(Fetch)(start + 2 * w) == words[w]) {
			w++;
		}
		if (w == d->words) {
			for (w = 0; w < d->words; w++) {
				RISC_NAME(Code)[RAM_INDEX(start + 2 * w)] = 1;
			}
			b->code = d->code;
			b->idle = d->idle;
			b->pure = d->pure;
			return true;
		}
	}
	return false;
}

// Sets aside the block just compiled at start from the words up to reach.
static void RISC_NAME(JitSetAside)(u32 start, u32 reach, const struct RISC_NAME(JitBlock)* b) {
	u32 const at = (start - RISC_RAM_BASE) >> 1, words = (reach - start) >> 1;
	u32 versions = 0;
	for (u32 k = RISC_NAME(DormantAt)[at]; k; k = RISC_NAME(Dormant)[k - 1].next) {
		versions++;
	}
	if (versions >= JIT_VERSIONS) {
		return;
	}
	if (RISC_NAME(DormantCount) == JIT_DORMANT || RISC_NAME(DormantWordCount) + words > JIT_DORMANT_WORDS) {
		RISC_NAME(JitFull) = true;
		RISC_NAME(JitDirty) = true;
		return;
	}
	struct RISC_NAME(JitDormant)* d = &RISC_NAME(Dormant)[RISC_NAME(DormantCount)++];
	*d = (struct RISC_NAME(JitDormant)) { b->code, RISC_NAME(DormantAt)[at], RISC_NAME(DormantWordCount), (u16) words, b->idle, b->pure };
	for (u32 w = 0; w < words; w++) {
		RISC_NAME(DormantWords)[RISC_NAME(DormantWordCount)++] = (u16) RISC_NAME(Fetch)(start + 2 * w);
	}
	RISC_NAME(DormantAt)[at] = RISC_NAME(DormantCount);
}

// Writes memory, or (the GPU's LOADP) reads it other than through the load the others use.
static bool RISC_NAME(JitStores)(u32 code) {
	return (code >= 45 && code <= 47) || code == 49 || code == 50 || code == 60 || code == 61 ||
		(!RISC_DSP && (code == 42 || code == 48));
}

// ---- What compiled code calls

static u32 RISC_NAME(JitLoad)(u32 a, u32 size) {
	return RISC_NAME(Load)(a, size);
}

static void RISC_NAME(JitStore)(u32 a, u32 v, u32 size) {
	RISC_NAME(Store)(a, v, size);
}

static void RISC_NAME(JitExec)(u32 op, u32 after) {
	CHIP.pc = after;
	RISC_NAME(Exec)(op);
}

// After a taken jump's delay slot: flags it stored are in force from the target on.
static void RISC_NAME(JitSlotCommit)(void) {
	if (CHIP.fw) {
		RISC_NAME(Commit)();
	}
}

// ---- Emitting

static void RISC_NAME(JitCall)(JX* x, const void* function) {
	a64_mov_x_imm(&x->e, 9, (uintptr_t) function);
	a64_call_c(&x->e, 9);
}

static inline void RISC_NAME(JitLd)(JX* x, int w, u32 n) {
	a64_ldr_w(&x->e, w, XB, 4 * n);
}

static inline void RISC_NAME(JitSt)(JX* x, int w, u32 n) {
	a64_str_w(&x->e, w, XB, 4 * n);
}

// Z and N from the host's flags (which the stores leave alone).
static void RISC_NAME(JitZN)(JX* x) {
	a64_cset_w(&x->e, 10, A64_EQ);
	a64_cset_w(&x->e, 12, A64_MI);
	a64_str_w(&x->e, 10, XS, OFF(fz));
	a64_str_w(&x->e, 12, XS, OFF(fn));
}

// Z and N of w9.
static void RISC_NAME(JitTestZN)(JX* x) {
	a64_tst_w(&x->e, 9, 9);
	RISC_NAME(JitZN)(x);
}

// The clock moved on (or back) by ticks, with x10: what a called function sees of the time is what the
// interpreter would have it see, the block's instructions so far counted.
static void RISC_NAME(JitClock)(JX* x, u32 ticks, bool back) {
	struct A64* e = &x->e;
	if (!ticks) {
		return;
	}
	a64_ldr_x(e, 10, XS, OFF(clock));
	if (back) {
		a64_sub_x_imm(e, 10, 10, ticks);
	} else {
		a64_add_x_imm(e, 10, 10, ticks);
	}
	a64_str_x(e, 10, XS, OFF(clock));
}

// The PC as the interpreter has it while it does the instruction that ends at after.
static void RISC_NAME(JitPc)(JX* x, u32 after) {
	a64_mov_w_imm(&x->e, 10, after);
	a64_str_w(&x->e, 10, XS, OFF(pc));
}

// The block left: the clock moved on by the native instructions' ticks and extra. The PC is set to pc,
// or with keep left as it is (a called function has set it).
static void RISC_NAME(JitLeave)(JX* x, u32 pc, u32 extra, bool keep) {
	struct A64* e = &x->e;
	if (!keep) {
		a64_mov_w_imm(e, 9, pc);
		a64_str_w(e, 9, XS, OFF(pc));
	}
	a64_ldr_x(e, 9, XS, OFF(clock));
	a64_add_x_imm(e, 9, 9, x->ticks + extra);
	a64_str_x(e, 9, XS, OFF(clock));
	if (x->exitCount < JIT_EXITS) {
		x->exits[x->exitCount++] = a64_b(e);
	} else {
		e->full = true;
	}
}

// After a call that may have stored somewhere that matters: the block left if it did, with the PC the
// call left and the clock moved on by the block's ticks and extra.
static void RISC_NAME(JitExitCheck)(JX* x, u32 extra) {
	struct A64* e = &x->e;
	if (x->slot) {
		return;
	}
	a64_mov_x_imm(e, 10, (uintptr_t) &RISC_NAME(Exit));
	a64_ldr_w(e, 9, 10, 0);
	a64ins* on = a64_cbz_w(e, 9);
	RISC_NAME(JitLeave)(x, 0, extra, true);
	a64_patch(on, e->p);
}

// A long loaded from the address in w9 into Rn: from the RAM here, anywhere else by the interpreter.
static void RISC_NAME(JitLoadLong)(JX* x, u32 n, u32 after, u32 ticks) {
	struct A64* e = &x->e;
	a64_mov_w_imm(e, 10, RISC_RAM_BASE);
	a64_sub_w(e, 10, 9, 10);
	a64_lsr_w_imm(e, 11, 10, __builtin_ctz(RISC_RAM_SIZE));
	a64ins* slow = a64_cbnz_w(e, 11);
	a64_lsr_w_imm(e, 10, 10, 2);
	a64_ldr_w_reg_lsl2(e, 9, XR, 10);
	a64ins* done = a64_b(e);
	a64_patch(slow, e->p);
	RISC_NAME(JitClock)(x, x->ticks + ticks, false);
	RISC_NAME(JitPc)(x, after);
	a64_mov_w(e, 0, 9);
	a64_mov_w_imm(e, 1, 2);
	RISC_NAME(JitCall)(x, RISC_NAME(JitLoad));
	a64_mov_w(e, 9, 0);
	RISC_NAME(JitClock)(x, x->ticks + ticks, true);
	a64_patch(done, e->p);
	RISC_NAME(JitSt)(x, 9, n);
}

// Rn stored as a long at the address in w9; after is the next instruction's address.
static void RISC_NAME(JitStoreLong)(JX* x, u32 n, u32 after, u32 ticks) {
	struct A64* e = &x->e;
	RISC_NAME(JitLd)(x, 12, n);
	a64_mov_w_imm(e, 10, RISC_RAM_BASE);
	a64_sub_w(e, 10, 9, 10);
	a64_lsr_w_imm(e, 11, 10, __builtin_ctz(RISC_RAM_SIZE));
	a64ins* slow = a64_cbnz_w(e, 11);
	a64_lsr_w_imm(e, 10, 10, 2);
	a64_mov_x_imm(e, 11, (uintptr_t) RISC_NAME(Code));
	a64_ldrb_w_reg(e, 11, 11, 10);
	a64ins* code = a64_cbnz_w(e, 11);
	a64_str_w_reg_lsl2(e, 12, XR, 10);
	a64ins* done = a64_b(e);
	a64_patch(slow, e->p);
	a64_patch(code, e->p);
	RISC_NAME(JitClock)(x, x->ticks + ticks, false);
	RISC_NAME(JitPc)(x, after);
	a64_mov_w(e, 0, 9);
	a64_mov_w(e, 1, 12);
	a64_mov_w_imm(e, 2, 2);
	RISC_NAME(JitCall)(x, RISC_NAME(JitStore));
	RISC_NAME(JitClock)(x, x->ticks + ticks, true);
	RISC_NAME(JitExitCheck)(x, ticks);
	a64_patch(done, e->p);
}

// One instruction other than a jump, at address; words is its length. Its ticks go on x->ticks, or onto
// the clock by the interpreter when it does the instruction.
static void RISC_NAME(JitInstruction)(JX* x, u32 op, u32 address, u32 imm, u32 words) {
	struct A64* e = &x->e;
	u32 const n = op & 31, m = op >> 5 & 31, quick = m ? m : 32, code = op >> 10, after = address + 2 * words;
	bool native = true;
	u32 ticks = RISC_T_WRITE;
	a64ins* const start = e->p;
	if (x->mac) {
		a64_str_w(e, WZR, XS, OFF(mac));
	}
	switch (code) {
	case 0:  // ADD
		RISC_NAME(JitLd)(x, 9, n);
		RISC_NAME(JitLd)(x, 10, m);
		a64_adds_w(e, 9, 9, 10);
		a64_cset_w(e, 11, A64_HS);
		RISC_NAME(JitZN)(x);
		a64_str_w(e, 11, XS, OFF(fc));
		RISC_NAME(JitSt)(x, 9, n);
		break;
	case 2:  // ADDQ
		RISC_NAME(JitLd)(x, 9, n);
		a64_adds_w_imm(e, 9, 9, quick);
		a64_cset_w(e, 11, A64_HS);
		RISC_NAME(JitZN)(x);
		a64_str_w(e, 11, XS, OFF(fc));
		RISC_NAME(JitSt)(x, 9, n);
		break;
	case 3:  // ADDQT
		RISC_NAME(JitLd)(x, 9, n);
		a64_add_w_imm(e, 9, 9, quick);
		RISC_NAME(JitSt)(x, 9, n);
		break;
	case 4:   // SUB
	case 30:  // CMP
		RISC_NAME(JitLd)(x, 9, n);
		RISC_NAME(JitLd)(x, 10, m);
		a64_subs_w(e, 9, 9, 10);
		a64_cset_w(e, 11, A64_LO);
		RISC_NAME(JitZN)(x);
		a64_str_w(e, 11, XS, OFF(fc));
		if (code == 4) {
			RISC_NAME(JitSt)(x, 9, n);
		} else {
			ticks = RISC_T_PLAIN;
		}
		break;
	case 6:  // SUBQ
		RISC_NAME(JitLd)(x, 9, n);
		a64_subs_w_imm(e, 9, 9, quick);
		a64_cset_w(e, 11, A64_LO);
		RISC_NAME(JitZN)(x);
		a64_str_w(e, 11, XS, OFF(fc));
		RISC_NAME(JitSt)(x, 9, n);
		break;
	case 7:  // SUBQT
		RISC_NAME(JitLd)(x, 9, n);
		a64_sub_w_imm(e, 9, 9, quick);
		RISC_NAME(JitSt)(x, 9, n);
		break;
	case 8:  // NEG
		RISC_NAME(JitLd)(x, 9, n);
		a64_mov_w_imm(e, 10, 0);
		a64_subs_w(e, 11, 10, 9);
		a64_cset_w(e, 9, A64_LO);
		RISC_NAME(JitZN)(x);
		a64_str_w(e, 9, XS, OFF(fc));
		RISC_NAME(JitSt)(x, 11, n);
		break;
	case 9:    // AND
	case 10:   // OR
	case 11:   // XOR
		RISC_NAME(JitLd)(x, 9, n);
		RISC_NAME(JitLd)(x, 10, m);
		if (code == 9) {
			a64_and_w(e, 9, 9, 10);
		} else if (code == 10) {
			a64_orr_w(e, 9, 9, 10);
		} else {
			a64_eor_w(e, 9, 9, 10);
		}
		RISC_NAME(JitSt)(x, 9, n);
		RISC_NAME(JitTestZN)(x);
		break;
	case 12:  // NOT
		RISC_NAME(JitLd)(x, 9, n);
		a64_mvn_w(e, 9, 9);
		RISC_NAME(JitSt)(x, 9, n);
		RISC_NAME(JitTestZN)(x);
		break;
	case 13:  // BTST
		RISC_NAME(JitLd)(x, 9, n);
		if (m) {
			a64_lsr_w_imm(e, 9, 9, m);
		}
		a64_mvn_w(e, 9, 9);
		a64_and_w_imm(e, 9, 9, 1);
		a64_str_w(e, 9, XS, OFF(fz));
		ticks = RISC_T_PLAIN;
		break;
	case 14:  // BSET
	case 15:  // BCLR
		RISC_NAME(JitLd)(x, 9, n);
		a64_mov_w_imm(e, 10, code == 14 ? 1u << m : ~(1u << m));
		if (code == 14) {
			a64_orr_w(e, 9, 9, 10);
		} else {
			a64_and_w(e, 9, 9, 10);
		}
		RISC_NAME(JitSt)(x, 9, n);
		RISC_NAME(JitTestZN)(x);
		break;
	case 16:  // MULT
	case 17:  // IMULT
		RISC_NAME(JitLd)(x, 9, n);
		RISC_NAME(JitLd)(x, 10, m);
		if (code == 16) {
			a64_uxth_w(e, 9, 9);
			a64_uxth_w(e, 10, 10);
		} else {
			a64_sxth_w(e, 9, 9);
			a64_sxth_w(e, 10, 10);
		}
		a64_mul_w(e, 9, 9, 10);
		RISC_NAME(JitSt)(x, 9, n);
		RISC_NAME(JitTestZN)(x);
		break;
	case 24:  // SHLQ
		RISC_NAME(JitLd)(x, 9, n);
		a64_lsr_w_imm(e, 11, 9, 31);
		a64_str_w(e, 11, XS, OFF(fc));
		if (quick != 32) {
			a64_lsl_w_imm(e, 9, 9, 32 - quick);
		}
		RISC_NAME(JitSt)(x, 9, n);
		RISC_NAME(JitTestZN)(x);
		break;
	case 25:  // SHRQ
	case 27:  // SHARQ
		RISC_NAME(JitLd)(x, 9, n);
		a64_and_w_imm(e, 11, 9, 1);
		a64_str_w(e, 11, XS, OFF(fc));
		if (code == 27) {
			a64_asr_w_imm(e, 9, 9, quick == 32 ? 31 : quick);
		} else if (quick == 32) {
			a64_mov_w_imm(e, 9, 0);
		} else {
			a64_lsr_w_imm(e, 9, 9, quick);
		}
		RISC_NAME(JitSt)(x, 9, n);
		RISC_NAME(JitTestZN)(x);
		break;
	case 29:  // RORQ
		RISC_NAME(JitLd)(x, 9, n);
		a64_lsr_w_imm(e, 11, 9, 31);
		a64_str_w(e, 11, XS, OFF(fc));
		if (quick != 32) {
			a64_ror_w_imm(e, 9, 9, quick);
		}
		RISC_NAME(JitSt)(x, 9, n);
		RISC_NAME(JitTestZN)(x);
		break;
	case 31: {  // CMPQ
		i32 const number = (i32) (m << 27) >> 27;
		RISC_NAME(JitLd)(x, 9, n);
		if (number >= 0) {
			a64_subs_w_imm(e, 9, 9, (u32) number);
		} else {
			a64_mov_w_imm(e, 10, (u32) number);
			a64_subs_w(e, 9, 9, 10);
		}
		a64_cset_w(e, 11, A64_LO);
		RISC_NAME(JitZN)(x);
		a64_str_w(e, 11, XS, OFF(fc));
		ticks = RISC_T_PLAIN;
		break;
	}
	case 34:  // MOVE
		RISC_NAME(JitLd)(x, 9, m);
		RISC_NAME(JitSt)(x, 9, n);
		break;
	case 35:  // MOVEQ
		a64_mov_w_imm(e, 9, m);
		RISC_NAME(JitSt)(x, 9, n);
		break;
	case 36:  // MOVETA
		RISC_NAME(JitLd)(x, 9, m);
		a64_str_w(e, 9, XA, 4 * n);
		break;
	case 37:  // MOVEFA
		a64_ldr_w(e, 9, XA, 4 * m);
		RISC_NAME(JitSt)(x, 9, n);
		break;
	case 38:  // MOVEI
		a64_mov_w_imm(e, 9, imm);
		RISC_NAME(JitSt)(x, 9, n);
		ticks = RISC_T_MOVEI;
		break;
	case 41:  // LOAD
		RISC_NAME(JitLd)(x, 9, m);
		RISC_NAME(JitLoadLong)(x, n, after, RISC_T_LOAD);
		ticks = RISC_T_LOAD;
		break;
	case 43:  // LOAD (R14+n)
	case 44:  // LOAD (R15+n)
		RISC_NAME(JitLd)(x, 9, code == 43 ? 14 : 15);
		a64_add_w_imm(e, 9, 9, 4 * quick);
		RISC_NAME(JitLoadLong)(x, n, after, RISC_T_LOAD + 2);
		ticks = RISC_T_LOAD + 2;
		break;
	case 58:  // LOAD (R14+Rm)
	case 59:  // LOAD (R15+Rm)
		RISC_NAME(JitLd)(x, 9, code == 58 ? 14 : 15);
		RISC_NAME(JitLd)(x, 10, m);
		a64_add_w(e, 9, 9, 10);
		RISC_NAME(JitLoadLong)(x, n, after, RISC_T_LOAD + 2);
		ticks = RISC_T_LOAD + 2;
		break;
	case 47:  // STORE
		RISC_NAME(JitLd)(x, 9, m);
		RISC_NAME(JitStoreLong)(x, n, after, RISC_T_STORE);
		ticks = RISC_T_STORE;
		break;
	case 49:  // STORE (R14+n)
	case 50:  // STORE (R15+n)
		RISC_NAME(JitLd)(x, 9, code == 49 ? 14 : 15);
		a64_add_w_imm(e, 9, 9, 4 * quick);
		RISC_NAME(JitStoreLong)(x, n, after, RISC_T_STORE + 1);
		ticks = RISC_T_STORE + 1;
		break;
	case 60:  // STORE (R14+Rm)
	case 61:  // STORE (R15+Rm)
		RISC_NAME(JitLd)(x, 9, code == 60 ? 14 : 15);
		RISC_NAME(JitLd)(x, 10, m);
		a64_add_w(e, 9, 9, 10);
		RISC_NAME(JitStoreLong)(x, n, after, RISC_T_STORE + 1);
		ticks = RISC_T_STORE + 1;
		break;
	case 51:  // MOVE PC
		a64_mov_w_imm(e, 9, address);
		RISC_NAME(JitSt)(x, 9, n);
		break;
	case 52:  // (a jump in a delay slot does nothing)
	case 53:
	case 57:  // NOP
		ticks = RISC_T_PLAIN;
		break;
	default:
		native = false;
		break;
	}
	if (native) {
		x->mac = false;
		x->ticks += ticks;
		return;
	}
	// The interpreter's: it clears or sets its own multiply flag and moves the clock on itself.
	e->p = start;
	RISC_NAME(JitClock)(x, x->ticks, false);
	a64_mov_w_imm(e, 0, op);
	a64_mov_w_imm(e, 1, after);
	RISC_NAME(JitCall)(x, RISC_NAME(JitExec));
	RISC_NAME(JitClock)(x, x->ticks, true);
	x->mac = code == 18 || code == 20;
	// The byte, word and phrase stores, which may have written anywhere.
	if (code == 45 || code == 46 || (!RISC_DSP && code == 48)) {
		RISC_NAME(JitExitCheck)(x, 0);
	}
}

// How many words the instruction at pc is, and a MOVEI's number.
static u32 RISC_NAME(JitLength)(u32 pc, u32 op, u32* imm) {
	if (op >> 10 != 38) {
		return 1;
	}
	*imm = RISC_NAME(Fetch)(pc + 2) | RISC_NAME(Fetch)(pc + 4) << 16;
	return 3;
}

static bool RISC_NAME(JitCompile)(u32 start, struct RISC_NAME(JitBlock)* b) {
	if (!RISC_NAME(JitCode)) {
		RISC_NAME(JitCode) = a64_code_alloc(JIT_CODE);
		if (!RISC_NAME(JitCode)) {
			RISC_NAME(JitOff) = true;
			return false;
		}
		// One instruction short of the end: a branch emitted once the code is out of room is where the
		// room ends, and is still patched (the block is then dropped).
		RISC_NAME(JitEnd) = RISC_NAME(JitCode) + JIT_CODE / sizeof(a64ins) - 1;
		RISC_NAME(JitNext) = RISC_NAME(JitCode);
	}
	u32 const last = RISC_RAM_BASE + RISC_RAM_SIZE;
	// The multiply flag may be set from before the block: its first instruction clears it.
	JX x = { .e = { .p = RISC_NAME(JitNext), .end = RISC_NAME(JitEnd) }, .mac = true };
	struct A64* e = &x.e;
	a64ins* const entry = e->p;
	a64_stp_x_pre(e, 29, 30, SP, -80);
	a64_stp_x(e, 19, 20, SP, 16);
	a64_stp_x(e, 21, 22, SP, 32);
	a64_stp_x(e, 23, 24, SP, 48);
	a64_stp_x(e, 25, 28, SP, 64);
	a64_mov_x(e, XS, 0);
	a64_ldr_w(e, 9, XS, OFF(bank));
	a64_add_x_lsl(e, XB, XS, 9, 2);
	a64_eor_w_imm(e, 9, 9, 32);
	a64_add_x_lsl(e, XA, XS, 9, 2);
	a64_mov_x_imm(e, XR, (uintptr_t) RISC_RAM);
	u32 pc = start, reach = start;  // reach: past the last word read
	bool ended = false;
	b->idle = false;
	b->pure = true;
	for (unsigned count = 0; count < JIT_MAX && !ended; count++) {
		// An instruction that doesn't all fit in the RAM is the interpreter's.
		if (pc + 6 > last) {
			break;
		}
		u32 const op = RISC_NAME(Fetch)(pc), code = op >> 10;
		u32 imm = 0;
		u32 const words = RISC_NAME(JitLength)(pc, op, &imm);
		for (u32 w = 0; w < words; w++) {
			RISC_NAME(Code)[RAM_INDEX(pc + 2 * w)] = 1;
		}
		reach = pc + 2 * words > reach ? pc + 2 * words : reach;
		if (RISC_NAME(JitStores)(code)) {
			b->pure = false;
		}
		if (code != 52 && code != 53) {
			RISC_NAME(JitInstruction)(&x, op, pc, imm, words);
			pc += 2 * words;
			continue;
		}
		// A jump: its condition (x28) and target (x29) are worked out first, then the instruction after
		// it is done, then the jump is made or not.
		u32 const slotAt = pc + 2;
		if (slotAt + 6 > last) {
			break;
		}
		u32 const cc = op & 31, slot = RISC_NAME(Fetch)(slotAt);
		u32 slotImm = 0;
		u32 const slotWords = RISC_NAME(JitLength)(slotAt, slot, &slotImm);
		for (u32 w = 0; w < slotWords; w++) {
			RISC_NAME(Code)[RAM_INDEX(slotAt + 2 * w)] = 1;
		}
		reach = slotAt + 2 * slotWords > reach ? slotAt + 2 * slotWords : reach;
		u32 const relative = slotAt + (u32) (((i32) (op << 22) >> 27) * 2);
		if (x.mac) {
			a64_str_w(e, WZR, XS, OFF(mac));
			x.mac = false;
		}
		x.ticks += RISC_T_PLAIN;
		a64_mov_w_imm(e, XT, 1);
		if (cc & 3) {
			a64_ldr_w(e, 9, XS, OFF(fz));
			if (cc & 1) {
				a64_eor_w_imm(e, 10, 9, 1);
				a64_and_w(e, XT, XT, 10);
			}
			if (cc & 2) {
				a64_and_w(e, XT, XT, 9);
			}
		}
		if (cc & 12) {
			a64_ldr_w(e, 9, XS, cc & 16 ? OFF(fn) : OFF(fc));
			if (cc & 4) {
				a64_eor_w_imm(e, 10, 9, 1);
				a64_and_w(e, XT, XT, 10);
			}
			if (cc & 8) {
				a64_and_w(e, XT, XT, 9);
			}
		}
		if (code == 52) {
			RISC_NAME(JitLd)(&x, XP, op >> 5 & 31);
		}
		b->idle = pc == start && code == 53 && !cc && relative == start && slot >> 10 == 57;
		u32 const slotCode = slot >> 10;
		if (RISC_NAME(JitStores)(slotCode)) {
			b->pure = false;
		}
		// A jump after a jump does nothing when the first is taken, and is a jump of its own (the
		// interpreter's, or another block's) when it isn't.
		bool const pair = slotCode == 52 || slotCode == 53;
		u32 const before = x.ticks;
		x.slot = true;
		if (pair) {
			x.ticks += RISC_T_PLAIN;
		} else {
			RISC_NAME(JitInstruction)(&x, slot, slotAt, slotImm, slotWords);
		}
		a64ins* const not = a64_cbz_w(e, XT);
		// Taken. Flags the instruction after it stored are in force from the target on.
		if ((slotCode >= 45 && slotCode <= 50) || slotCode == 60 || slotCode == 61) {
			RISC_NAME(JitCall)(&x, RISC_NAME(JitSlotCommit));
		}
		if (code == 52) {
			a64_mov_w_imm(e, 10, ~1u);
			a64_and_w(e, 9, XP, 10);
		} else {
			a64_mov_w_imm(e, 9, relative);
		}
		a64_str_w(e, 9, XS, OFF(pc));
		a64_ldr_x(e, 9, XS, OFF(clock));
		a64_add_x_imm(e, 9, 9, x.ticks + (code == 52 ? RISC_T_JUMP : RISC_T_JR));
		a64_str_x(e, 9, XS, OFF(clock));
		if (x.exitCount < JIT_EXITS) {
			x.exits[x.exitCount++] = a64_b(e);
		} else {
			e->full = true;
		}
		a64_patch(not, e->p);
		// Not taken: a store after it that wrote the PC or the flags ends the block as it left things.
		x.slot = false;
		if ((slotCode >= 45 && slotCode <= 50) || slotCode == 60 || slotCode == 61) {
			RISC_NAME(JitExitCheck)(&x, 0);
		}
		if (pair) {
			x.ticks = before;
			pc = slotAt;
			ended = true;
			continue;
		}
		pc = slotAt + 2 * slotWords;
		ended = true;
	}
	if (pc == start) {
		return false;
	}
	RISC_NAME(JitLeave)(&x, pc, 0, false);
	a64ins* const epilogue = e->p;
	a64_ldp_x(e, 19, 20, SP, 16);
	a64_ldp_x(e, 21, 22, SP, 32);
	a64_ldp_x(e, 23, 24, SP, 48);
	a64_ldp_x(e, 25, 28, SP, 64);
	a64_ldp_x_post(e, 29, 30, SP, 80);
	a64_ret(e);
	for (unsigned i = 0; i < x.exitCount; i++) {
		a64_patch(x.exits[i], epilogue);
	}
	if (e->full) {
		// Out of room: everything is dropped, and the interpreter does this stretch this time.
		RISC_NAME(JitFull) = true;
		RISC_NAME(JitDirty) = true;
		return false;
	}
	__builtin___clear_cache((char*) entry, (char*) e->p);
	RISC_NAME(JitNext) = e->p;
	b->code = (void (*)(struct Risc*)) (void*) entry;
	RISC_NAME(JitSetAside)(start, reach, b);
	return true;
}

// In Fast a wait is passed over exactly: a few compiled blocks with no store in them that come back to
// where they started, having read only RAM, with every register, flag and latch as it was, will go
// round the same way until something outside changes, and nothing outside changes while Run is going
// (no other part runs, and no event is taken, until it returns). So the clock is moved on by whole
// rounds, the last of them run as usual, and everything is as running them all leaves it.
//
// Looking costs a copy of the processor's state and some time after each block, so the blocks of a loop
// that came round changed (one doing work, or counting down) are each left alone the next LOOP_REST
// times they are run: a block's rest, kept from turn to turn, and seen before the block is run, so a
// block resting costs little more than one that stores. It changes only how soon a wait is found, never
// what running it does. A block that stores is never looked at, so it runs as it would without this.
// A wait is watched for only when the turn has more than LOOP_LEFT ticks still to go: with fewer
// there are no rounds to pass over worth the copy and the comparison (a processor kept to short turns
// would pay for them over and over and pass over nothing).
#ifndef LOOP_LEFT
#define LOOP_LEFT 32
#endif
enum { LOOP_MOST = 8, LOOP_REST = 255 };
static u32 RISC_NAME(LoopAt);                  // where the wait being watched goes round from, or 0
static u32 RISC_NAME(LoopBlocks);              // blocks run since it was last there
static u32 RISC_NAME(LoopRound)[LOOP_MOST + 1];  // where they start (and the one that came back)
static u64 RISC_NAME(LoopClock);               // the clock when it was last there
static struct Risc RISC_NAME(LoopSeen);        // the processor when the watch began

#define LOOP_REST_AT(a) RISC_NAME(Blocks)[((a) - RISC_RAM_BASE) >> 1].rest

// The wait being watched isn't one: its blocks rest.
static void RISC_NAME(LoopRest)(u8 rest) {
	LOOP_REST_AT(RISC_NAME(LoopAt)) = rest;
	for (u32 i = 0; i < RISC_NAME(LoopBlocks); i++) {
		LOOP_REST_AT(RISC_NAME(LoopRound)[i]) = rest;
	}
	RISC_NAME(LoopAt) = 0;
}

// A wait found is carried on into the turns after it. When it is found, with a whole round to go
// before the turn ends, that round is run by the interpreter with every place it reads noted (only
// RAM: see Note), and if it comes back as it was the wait is kept: its round, and at the end of the
// turn the processor as it stands. The next turn begins where that one ended; if the processor is
// still as it was, its code unchanged and every place the round reads holding what it did, the wait
// goes round the same way: the clock is moved on by whole rounds before the turn is run as usual, and
// the turn ends where running every round would have ended it. One turn that isn't so drops it.
static u64 RISC_NAME(WaitRound);       // the wait kept, or 0
static bool RISC_NAME(WaitPassed);     // it was gone on with in this turn
static struct Risc RISC_NAME(WaitEnd);  // the processor when the last turn ended

// Runs the round of the wait just found (at its start, a whole round before until) in the interpreter,
// noting what it reads. true: it came back as it was (and NoteFailed says whether what it read was all
// noted).
static NOINLINE bool RISC_NAME(WaitNote)(u64 round) {
	size_t const compared = offsetof(struct Risc, clock);
	u64 const end = CHIP.clock + round;
	u32 const at = CHIP.pc;
	RISC_NAME(WaitReads) = 0;
	RISC_NAME(NoteFailed) = false;
	RISC_NAME(Noting) = true;
	for (unsigned steps = 0; CHIP.clock < end && steps < 4 * JIT_MAX * LOOP_MOST; steps++) {
		RISC_NAME(Step)();
	}
	RISC_NAME(Noting) = false;
	return CHIP.clock == end && CHIP.pc == at && !memcmp(&CHIP, &RISC_NAME(LoopSeen), compared);
}

// A turn begun: the wait kept gone on with, if nothing it depends on has changed.
static void RISC_NAME(WaitTurn)(u64 until) {
	size_t const compared = offsetof(struct Risc, clock);
	u64 const round = RISC_NAME(WaitRound);
	RISC_NAME(WaitPassed) = false;
	RISC_NAME(WaitRound) = 0;
	if (!round || RISC_MODE != MODE_FAST || RISC_NAME(JitDirty) || RISC_NAME(JitOff) || CHIP.clock >= until ||
		memcmp(&CHIP, &RISC_NAME(WaitEnd), compared)) {
		return;
	}
	for (u32 i = 0; i < RISC_NAME(WaitReads); i++) {
		const struct RISC_NAME(WaitRead)* r = &RISC_NAME(WaitRead)[i];
		if (RISC_NAME(ReadAgain)(r->at, r->size) != r->value) {
			return;
		}
	}
	CHIP.clock += (until - 1 - CHIP.clock) / round * round;
	RISC_NAME(WaitRound) = round;
	RISC_NAME(WaitPassed) = true;
}

// A turn over: the processor kept as it stands if the wait was gone on with, else the wait dropped.
static void RISC_NAME(WaitTurnEnd)(void) {
	if (RISC_NAME(WaitPassed) && RISC_NAME(WaitRound)) {
		memcpy(&RISC_NAME(WaitEnd), &CHIP, offsetof(struct Risc, clock));
	} else {
		RISC_NAME(WaitRound) = 0;
	}
}

// Runs a block that stores nothing, then looks at whether the processor is going round a wait.
static NOINLINE void RISC_NAME(JitRunPure)(const struct RISC_NAME(JitBlock)* b, u64 until) {
	size_t const compared = offsetof(struct Risc, clock);
	u32 const at = CHIP.pc, start = RISC_NAME(LoopAt);
	RISC_NAME(Outside) = 0;
	b->code(&CHIP);
	if (CHIP.fw == 1) {
		CHIP.fw = 2;
	}
	if (RISC_NAME(Outside) || RISC_NAME(Exit) || CHIP.fw) {
		// A wait that is over (an interrupt taken, its loop left). A loop that reads the hardware is
		// never one that can be passed over: this block rests, and so does the loop being watched.
		if (RISC_NAME(Outside)) {
			LOOP_REST_AT(at) = LOOP_REST;
			if (start) {
				RISC_NAME(LoopRest)(LOOP_REST);
			}
		}
		RISC_NAME(LoopAt) = 0;
	} else if (start && CHIP.pc == start) {
		if (!memcmp(&CHIP, &RISC_NAME(LoopSeen), compared)) {
			// The rounds that end before until; the last is run, as it may stop part way. The first of
			// them is run by the interpreter, noting what it reads, so the wait can be kept.
			u64 const round = CHIP.clock - RISC_NAME(LoopClock);
			if (round && CHIP.clock + round < until) {
				if (RISC_NAME(WaitNote)(round)) {
					CHIP.clock += (until - 1 - CHIP.clock) / round * round;
					if (!RISC_NAME(NoteFailed)) {
						RISC_NAME(WaitRound) = round;
						RISC_NAME(WaitPassed) = true;
					}
				}
			}
			RISC_NAME(LoopClock) = CHIP.clock;
			RISC_NAME(LoopBlocks) = 0;
			return;
		}
		RISC_NAME(LoopRound)[RISC_NAME(LoopBlocks)++] = at;
		RISC_NAME(LoopRest)(LOOP_REST);
	} else if (start && RISC_NAME(LoopBlocks) == LOOP_MOST) {
		// Too long to be a wait, or a wait left by its end: looked at again sooner.
		RISC_NAME(LoopRest)(LOOP_REST / 8);
	} else if (start) {
		RISC_NAME(LoopRound)[RISC_NAME(LoopBlocks)++] = at;
	} else if (CHIP.pc <= at && RISC_NAME(InRam)(CHIP.pc)) {
		// A jump back: where a wait would start going round, unless its first block is resting or the
		// turn is nearly over.
		if (!LOOP_REST_AT(CHIP.pc) && CHIP.clock + LOOP_LEFT < until) {
			RISC_NAME(LoopAt) = CHIP.pc;
			RISC_NAME(LoopBlocks) = 0;
			RISC_NAME(LoopClock) = CHIP.clock;
			memcpy(&RISC_NAME(LoopSeen), &CHIP, compared);
		}
	}
}

#undef LOOP_REST_AT

// Runs the block at the PC, if it is in the RAM. false: the interpreter does an instruction instead.
static bool RISC_NAME(JitRun)(u64 until) {
	if (RISC_NAME(JitOff) || !RISC_NAME(InRam)(CHIP.pc)) {
		return false;
	}
	if (RISC_NAME(JitDirty)) {
		RISC_NAME(JitFlush)();
	}
	struct RISC_NAME(JitBlock)* b = &RISC_NAME(Blocks)[(CHIP.pc - RISC_RAM_BASE) >> 1];
	if (!b->code && !RISC_NAME(JitRevive)(CHIP.pc, b) && !RISC_NAME(JitCompile)(CHIP.pc, b)) {
		return false;
	}
	if (b->idle) {
		CHIP.mac = 0;
		CHIP.clock = until;
		return true;
	}
	RISC_NAME(Exit) = 0;
	if (UNLIKELY(b->pure)) {
		if (!b->rest) {
			RISC_NAME(JitRunPure)(b, until);
			return true;
		}
		b->rest--;
	}
	RISC_NAME(LoopAt) = 0;  // a block that stores is never part of a wait
	b->code(&CHIP);
	// A flags store ended the block: the instruction after it is the interpreter's.
	if (CHIP.fw == 1) {
		CHIP.fw = 2;
	}
	return true;
}

#undef JX
#undef OFF
