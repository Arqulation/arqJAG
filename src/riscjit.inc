/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The RISC processor's recompiler, included by risc.inc, with the emitter arqSAT's and arqGEN's
// SH-2 recompilers use (AArch64, or its operations as x86-64 code). A block is the instructions in
// local RAM from a PC to the first jump and the instruction after it, done one after another as the
// interpreter does them and costing the same ticks, without what the interpreter looks at between
// instructions: interrupts are taken in the run loop, never inside a block, and compiled code goes
// back there whenever one could have become due (see JitGoOn). The common instructions are
// native code; the others are the interpreter's own (Exec). A store that changes what the rest of the
// block would do (the flags or control register, or code a block was made from) ends the block after
// it, and the interpreter runs the instruction that follows a flags store. A block that is only a jump
// to itself is a wait for an interrupt, and in Fast is passed over to the end of the turn. In Exact and
// Balanced a turn ends at the instruction the interpreter would end it at (JitStop), so what they do is
// the same with compiled code as without; Fast lets a block run on to its end, and passes over waits.

#if defined(__x86_64__)
// x0-x30 (-1: a slot): x0-x2 for calls of C, x9-x12 scratch, x19 the processor, x22 and x25 its two
// register banks, x24 its RAM, x26 the clock the turn ends at, x28 and x29 a jump's condition and
// target.
#define A64X64_MAP { RDI, RSI, RDX, -1, -1, -1, -1, -1, -1, RAX, RCX, R8, R9, -1, -1, -1, -1, -1, -1, RBX, -1, -1, R12, -1, RBP, R13, -1, -1, R14, R15, -1 }
#include "x64a64.h"
#elif defined(__arm__)
#include "a32a64.h"
#else
#include "a64emit.h"
#endif

// An address stored at the one in rn, and loaded from the table at rn by the number in rm.
#if !defined(__arm__) && !defined(JIT_PTR)
#define JIT_PTR
static inline void a64_str_ptr(struct A64* e, int rt, int rn) {
	a64_str_x(e, rt, rn, 0);
}
static inline void a64_ldr_ptr_reg(struct A64* e, int rt, int rn, int rm) {
	a64_ldr_x_reg_lsl3(e, rt, rn, rm);
}
#endif

enum { JIT_MAX = 48, JIT_CODE = 16 << 20, JIT_EXITS = 8 * JIT_MAX + 8 };

struct RISC_NAME(JitBlock) {
	const void* code;
	bool idle;  // a jump to itself
	bool head;  // compiled as a loop's head, with the check that leaves for the run loop (see Heads)
};

static struct RISC_NAME(JitBlock) RISC_NAME(Blocks)[RISC_RAM_SIZE >> 1];
// The code a jump through a register goes on into, by where it lands: a block's, or NULL for none (not
// compiled, or a jump to itself).
static const void* RISC_NAME(Go)[RISC_RAM_SIZE >> 1];
static a64ins *RISC_NAME(JitCode), *RISC_NAME(JitNext), *RISC_NAME(JitEnd);
static bool RISC_NAME(JitOff);
static bool RISC_NAME(JitFull);  // out of room: everything compiled is dropped

// Compiled code is entered as arqGBA's is, through one piece of code (JitEnter) that saves what C keeps
// and sets up the registers compiled code works with, and left through its other end (JitExitCode):
// blocks have no frame of their own, so one goes straight on into another. A block's exit to a place
// it knows (the end of its run, a relative jump's target) is linked to the block there the first time
// it is left that way and that block exists; a jump through a register looks its target up in Go. Either
// goes on only while the turn has time left and nothing has asked for the run loop (a store that set
// Exit, or an interrupt latched after a multiply). Links are undone when the compiled code is dropped,
// and those to a block when it is compiled again.
enum { JIT_LINKS = 16384 };
static void (*RISC_NAME(JitEnter))(struct Risc* S, u64 until, const void* entry);
static a64ins* RISC_NAME(JitExitCode);
static a64ins* RISC_NAME(JitBase);   // where blocks start, after JitEnter and JitExitCode
static a64ins* RISC_NAME(LinkFrom);  // the link site the last exit left by, if it can be linked
static u32 RISC_NAME(LinkTo);        // and where it goes
static a64ins* RISC_NAME(Links)[JIT_LINKS];
static u32 RISC_NAME(LinkTarget)[JIT_LINKS];
static u32 RISC_NAME(LinkCount);

// Dormant blocks, as arqGBA's recompiler has them: every block compiled is set aside with the words it
// was made from, and when the RAM changes under it and the same words come back (programs load one
// piece of code over another again and again) it is revived, not compiled again. At most JIT_VERSIONS
// are set aside for one place (code that writes into itself makes new ones all the time); when the
// room for them or for code runs out, everything starts again. Outside Fast a turn ends at any
// instruction and a block is made from there, so a program that loads code all the time makes some
// ten times the blocks: the room is for that (memory never written to isn't used).
enum { JIT_DORMANT = 32768, JIT_DORMANT_WORDS = 1 << 21, JIT_VERSIONS = 8 };
struct RISC_NAME(JitDormant) {
	const void* code;
	u32 next;    // the next dormant block made at the same place, + 1 (0: none)
	u32 source;  // where its words are in DormantWords
	u16 words;   // how many, from its first instruction on
	bool idle, head;
	u32 jumpTo, jumpAt;  // the loop its jump back makes, for Spans, or 0
};
static struct RISC_NAME(JitDormant) RISC_NAME(Dormant)[JIT_DORMANT];
static u16 RISC_NAME(DormantWords)[JIT_DORMANT_WORDS];
static u32 RISC_NAME(DormantAt)[RISC_RAM_SIZE >> 1];  // the latest dormant block made at each place, + 1
static u32 RISC_NAME(DormantCount), RISC_NAME(DormantWordCount);

struct RISC_NAME(JitCtx) {
	struct A64 e;
	a64ins* exits[JIT_EXITS];
	// Balanced: the block's code with JitStop before each instruction (stops: where each one is), then
	// again without (JitCompile).
	a64ins* stops[JIT_MAX + 1];
	u32 most;            // the ticks at the last JitStop
	u32 stopCount;       // instructions with one
	bool free;           // the code without them is being emitted
	const a64ins* next;  // in it, where the code with them has the next instruction (NULL: no JitStop from there on)
	unsigned exitCount;
	u32 ticks;  // of the native instructions so far
	bool mac;   // the interpreter's "last was IMULTN or IMACN" may be set
	bool slot;  // the instruction after a jump: the block ends after it whatever it stores
	bool issued;  // an instruction begun: pend is what the last left (Pend), stored when the block is left
	u32 pend;
};

#define JX struct RISC_NAME(JitCtx)
#define OFF(field) ((u32) offsetof(struct Risc, field))
enum { XS = 19, XB = 22, XA = 25, XR = 24, XU = 26, XT = 28, XP = 29 };

// A link site back to what it was before it was linked: the way out to the run loop.
static void RISC_NAME(JitUnlink)(a64ins* site) {
#if defined(__x86_64__)
	static const u8 nop5[5] = { 0x0F, 0x1F, 0x44, 0x00, 0x00 };
	memcpy(site, nop5, sizeof(nop5));
#elif defined(__arm__)
	a64_unlink(site);
#else
	codeMemWrite();
	*site = 0xD503201F;
	codeMemRun();
	codeMemFlush((char*) site, (char*) (site + 1));
#endif
}

// The RAM changed under compiled code: no block is in use until it is found or compiled again.
static void RISC_NAME(JitFlush)(void) {
	for (u32 i = 0; i < RISC_NAME(LinkCount); i++) {
		RISC_NAME(JitUnlink)(RISC_NAME(Links)[i]);
	}
	RISC_NAME(LinkCount) = 0;
	RISC_NAME(LinkFrom) = NULL;
	memset(RISC_NAME(Blocks), 0, sizeof(RISC_NAME(Blocks)));
	memset(RISC_NAME(Go), 0, sizeof(RISC_NAME(Go)));
	memset(RISC_NAME(Code), 0, sizeof(RISC_NAME(Code)));
	if (RISC_NAME(JitFull)) {
		RISC_NAME(JitNext) = RISC_NAME(JitBase);
		memset(RISC_NAME(DormantAt), 0, sizeof(RISC_NAME(DormantAt)));
		RISC_NAME(DormantCount) = RISC_NAME(DormantWordCount) = 0;
		RISC_NAME(JitFull) = false;
	}
	RISC_NAME(JitDirty) = false;
}

static bool RISC_NAME(IsHead)(u32 pc);
static void RISC_NAME(SpanAdd)(u32 head, u32 end);

// A dormant block made from what the RAM holds at start now, revived as b (one compiled with the head's
// check only while start is a head, and one without only while it isn't).
static bool RISC_NAME(JitRevive)(u32 start, struct RISC_NAME(JitBlock)* b) {
	bool const head = RISC_NAME(IsHead)(start);
	u32 const at = (start - RISC_RAM_BASE) >> 1;
	for (u32 k = RISC_NAME(DormantAt)[at]; k; k = RISC_NAME(Dormant)[k - 1].next) {
		const struct RISC_NAME(JitDormant)* d = &RISC_NAME(Dormant)[k - 1];
		if (d->head != head) {
			continue;
		}
		const u16* words = &RISC_NAME(DormantWords)[d->source];
		u32 w = 0;
		while (w < d->words && RISC_NAME(Fetch)(start + 2 * w) == words[w]) {
			w++;
		}
		if (w == d->words) {
			for (w = 0; w < d->words; w++) {
				RISC_NAME(Code)[RAM_INDEX(start + 2 * w)] = CODE_JIT;
			}
			b->code = d->code;
			b->idle = d->idle;
			b->head = d->head;
			RISC_NAME(Go)[at] = d->idle ? NULL : d->code;
			// Its loop known again, if it was forgotten since (WaitsForget).
			if (d->jumpAt) {
				RISC_NAME(SpanAdd)(d->jumpTo, d->jumpAt);
			}
			return true;
		}
	}
	return false;
}

// Sets aside the block just compiled at start from the words up to reach.
static void RISC_NAME(JitSetAside)(u32 start, u32 reach, const struct RISC_NAME(JitBlock)* b, u32 jumpTo, u32 jumpAt) {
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
	*d = (struct RISC_NAME(JitDormant)) { b->code, RISC_NAME(DormantAt)[at], RISC_NAME(DormantWordCount), (u16) words, b->idle, b->head, jumpTo, jumpAt };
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

// What the last instruction begun left for the next, stored for the block after or the interpreter.
static void RISC_NAME(JitPend)(JX* x) {
	if (x->issued) {
		a64_mov_w_imm(&x->e, 10, x->pend);
		a64_str_w(&x->e, 10, XS, OFF(pend));
	}
}

// An instruction begun: its wait in the pipeline, known here after another of the block's, and worked
// out as the block runs for its first (Stall's tests on what the last left, for the registers and flags
// this one reads): two ticks for a register it reads being loaded, else one for any of the rest.
static void RISC_NAME(JitIssue)(JX* x, u32 op) {
	struct A64* e = &x->e;
	if (x->issued) {
		x->ticks += RISC_NAME(Stall)(x->pend, op);
	} else {
		u32 const uses = RISC_NAME(Uses)[op >> 10];
		u32 reads[4], count = 0;
		if (uses & RISC_RN) {
			reads[count++] = (op & 31) + 1;
		}
		if (uses & RISC_RM) {
			reads[count++] = (op >> 5 & 31) + 1;
		}
		if (uses & RISC_R14) {
			reads[count++] = 15;
		}
		if (uses & RISC_R15) {
			reads[count++] = 16;
		}
		bool const flags = (uses & RISC_USEF) || ((uses & RISC_JMP) && (op & 31)), mem = uses & RISC_MEM;
		if (count || flags || mem) {
			a64ins *two[4], *one[3];
			u32 ones = 0;
			a64_ldr_w(e, 10, XS, OFF(pend));
			if (count) {
				a64_ubfm_w(e, 11, 10, 8, 13);
				for (u32 i = 0; i < count; i++) {
					a64_cmp_w_imm(e, 11, reads[i]);
					two[i] = a64_bcond(e, A64_EQ);
				}
				a64_and_w_imm(e, 11, 10, 63);
				if (count >= 2) {
					one[ones++] = a64_cbnz_w(e, 11);
				} else {
					a64_cmp_w_imm(e, 11, reads[0]);
					one[ones++] = a64_bcond(e, A64_EQ);
				}
			}
			if (flags) {
				one[ones++] = a64_tbnz(e, 10, 16);
			}
			if (mem) {
				one[ones++] = a64_tbnz(e, 10, 17);
			}
			a64ins* const none = a64_b(e);
			for (u32 i = 0; i < count; i++) {
				a64_patch(two[i], e->p);
			}
			a64_mov_w_imm(e, 11, 2);
			a64ins* const join = a64_b(e);
			for (u32 i = 0; i < ones; i++) {
				a64_patch(one[i], e->p);
			}
			a64_mov_w_imm(e, 11, 1);
			a64_patch(join, e->p);
			a64_ldr_x(e, 10, XS, OFF(clock));
			a64_add_x(e, 10, 10, 11);
			a64_str_x(e, 10, XS, OFF(clock));
			a64_patch(none, e->p);
		}
	}
	x->issued = true;
	x->pend = RISC_NAME(Pend)(op);
}

// The block left: the clock moved on by the native instructions' ticks and extra. The PC is set to pc,
// or with keep left as it is (a called function has set it).
static void RISC_NAME(JitLeave)(JX* x, u32 pc, u32 extra, bool keep) {
	struct A64* e = &x->e;
	RISC_NAME(JitPend)(x);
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

// Exact and Balanced: the interpreter does an instruction only while the turn has time left, so compiled
// code stops where it would, before the instruction at pc if the clock (with the ticks so far) has
// reached the turn's end.
static void RISC_NAME(JitStop)(JX* x, u32 pc) {
	struct A64* e = &x->e;
	a64_ldr_x(e, 9, XS, OFF(clock));
	a64_add_x_imm(e, 9, 9, x->ticks);
	a64_cmp_x(e, 9, XU);
	a64ins* const on = a64_bcond(e, A64_LO);
	RISC_NAME(JitLeave)(x, pc, 0, false);
	a64_patch(on, e->p);
}

// In a block's code without JitStop, after a call that may have taken any time: on in the code with it, at
// the next instruction, unless the turn still has time for the rest of the block.
static void RISC_NAME(JitTimeLeft)(JX* x) {
	struct A64* e = &x->e;
	if (!x->free || !x->next) {
		return;
	}
	a64_ldr_x(e, 9, XS, OFF(clock));
	a64_add_x_imm(e, 9, 9, x->most);
	a64_cmp_x(e, 9, XU);
	a64_patch(a64_bcond(e, A64_HS), x->next);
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

// The block's end, with its PC and clock stored: on into the block at target if the turn has time left
// and nothing has asked for the run loop, else back to the run loop. A known target (indirect false) is
// reached through a link site, linked the first time the run loop is asked to; a jump through a register
// looks the PC it stored up in Go. Whatever could let an interrupt be taken or stop the processor is a
// store that sets Exit; the run loop's other reason not to run compiled code, an interrupt latched as a
// multiply finishes, is looked for only after an instruction that may have left the multiply flag set.
static void RISC_NAME(JitGoOn)(JX* x, u32 target, bool indirect) {
	struct A64* e = &x->e;
	a64_ldr_x(e, 9, XS, OFF(clock));
	a64_cmp_x(e, 9, XU);
	a64ins* const over = a64_bcond(e, A64_HS);
	a64_mov_x_imm(e, 10, (uintptr_t) &RISC_NAME(Exit));
	a64_ldr_w(e, 9, 10, 0);
	a64ins* const asked = a64_cbnz_w(e, 9);
	a64ins* latched = NULL;
	if (x->mac) {
		a64_ldr_w(e, 9, XS, OFF(latch));
		latched = a64_cbnz_w(e, 9);
	}
	a64ins* outside = NULL;
	a64ins* none = NULL;
	if (indirect) {
		a64_ldr_w(e, 9, XS, OFF(pc));
		a64_mov_w_imm(e, 10, RISC_RAM_BASE);
		a64_sub_w(e, 10, 9, 10);
		a64_lsr_w_imm(e, 11, 10, __builtin_ctz(RISC_RAM_SIZE));
		outside = a64_cbnz_w(e, 11);
		a64_lsr_w_imm(e, 10, 10, 1);
		a64_mov_x_imm(e, 11, (uintptr_t) RISC_NAME(Go));
		a64_ldr_ptr_reg(e, 12, 11, 10);
		none = a64_cbz_x(e, 12);
		a64_br(e, 12);
	} else {
		a64ins* const site = a64_link_site(e);
		a64_mov_x_imm(e, 9, (uintptr_t) site);
		a64_mov_x_imm(e, 10, (uintptr_t) &RISC_NAME(LinkFrom));
		a64_str_ptr(e, 9, 10);
		a64_mov_w_imm(e, 9, target);
		a64_mov_x_imm(e, 10, (uintptr_t) &RISC_NAME(LinkTo));
		a64_str_w(e, 9, 10, 0);
	}
	a64_patch(over, e->p);
	a64_patch(asked, e->p);
	if (latched) {
		a64_patch(latched, e->p);
	}
	if (indirect) {
		a64_patch(outside, e->p);
		a64_patch(none, e->p);
	}
	if (x->exitCount < JIT_EXITS) {
		x->exits[x->exitCount++] = a64_b(e);
	} else {
		e->full = true;
	}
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
	if (x->free && x->next) {
		RISC_NAME(JitSt)(x, 9, n);
		RISC_NAME(JitTimeLeft)(x);
		a64ins* const on = a64_b(e);
		a64_patch(done, e->p);
		RISC_NAME(JitSt)(x, 9, n);
		a64_patch(on, e->p);
		return;
	}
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
	RISC_NAME(JitTimeLeft)(x);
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
	// (Out of room, the emitter is no longer in the buffer, and going back there would write past its end:
	// the block is dropped anyway.)
	if (e->full) {
		return;
	}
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
	RISC_NAME(JitTimeLeft)(x);
}

// ---- Waits
//
// In Fast a wait is passed over exactly: compiled code that stores nothing, going round from a place
// back to it with every register, flag and latch as it was, having read only its RAM, goes round the same
// way until something outside changes, and nothing outside changes while Run is going (no other part
// runs, and no event is taken, until it returns). So the clock is moved on by whole rounds, the last
// of them run as usual, and everything is as running them all leaves it.
//
// Waits are looked for where arqGBA's recompiler looks for idle loops. A block that ends in a relative
// jump back to its own start or a little before it makes a span, from the place jumped to (the head)
// to the jump: a loop that may be a wait. When turns keep ending inside a span (SPAN_NOMINATE times in
// a frame) its head becomes one of the HEADS heads, in place of the one that has passed over least, and
// is compiled again with a check at its start: the first head come to in a turn (HeadsOn) leaves for
// the run loop there, before it does anything. The run loop runs a round from there in the interpreter
// (Probe), noting every place it reads; if it comes back as it began, the clock is moved on by the
// rounds that end before the turn does, and the wait can be kept into the turns after (WaitRound). A
// head where that keeps failing is probed less and less often, and one probed HEAD_GIVE_UP times
// without passing over anything is no longer a head.
enum { SPANS = 64, SPAN_BYTES = 1024, SPAN_NOMINATE = 16, HEADS = 8, HEAD_GIVE_UP = 64, PROBE_STEPS = 256 };
struct RISC_NAME(Span) {
	u32 head, end, hits, frame;
};
static struct RISC_NAME(Span) RISC_NAME(Spans)[SPANS];
static u32 RISC_NAME(SpanNext);
static u8 RISC_NAME(SpanOf)[RISC_RAM_SIZE >> 1];  // the span a place is in, + 1; 0 none, 0xff not looked up
struct RISC_NAME(Head) {
	u32 at, probes, skips;
	u32 round;       // the round of the last wait found there
	u8 fails, wait;  // probes in a row that found no wait; times it is come to before the next probe
};
static struct RISC_NAME(Head) RISC_NAME(Heads)[HEADS];
static u32 RISC_NAME(HeadCount);
static u32 RISC_NAME(Rejected)[HEADS], RISC_NAME(RejectedNext);
static u32 RISC_NAME(HeadsOn);  // a turn has begun and no head has left for the run loop in it

static bool RISC_NAME(IsHead)(u32 pc) {
	for (unsigned i = 0; i < HEADS; i++) {
		if (RISC_NAME(Heads)[i].at == pc) {
			return true;
		}
	}
	return false;
}

static void RISC_NAME(SpanAdd)(u32 head, u32 end) {
	for (unsigned i = 0; i < SPANS; i++) {
		if (RISC_NAME(Spans)[i].head == head) {
			return;
		}
	}
	RISC_NAME(Spans)[RISC_NAME(SpanNext)] = (struct RISC_NAME(Span)) { head, end, 0, 0 };
	RISC_NAME(SpanNext) = (RISC_NAME(SpanNext) + 1) % SPANS;
	memset(RISC_NAME(SpanOf), 0xff, sizeof(RISC_NAME(SpanOf)));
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
		codeMemWrite();
		// One instruction short of the end: a branch emitted once the code is out of room is where the
		// room ends, and is still patched (the block is then dropped).
		RISC_NAME(JitEnd) = RISC_NAME(JitCode) + JIT_CODE / sizeof(a64ins) - 1;
		// JitEnter (x0 the processor, x1 the clock the turn ends at, x2 the block) and JitExitCode.
		struct A64 t = { .p = RISC_NAME(JitCode), .end = RISC_NAME(JitEnd) };
#if defined(__arm__)
		a32Enter(&t, OFF(bank), RISC_RAM);
		RISC_NAME(JitExitCode) = t.p;
		a32Leave(&t);
#else
		a64_stp_x_pre(&t, 29, 30, SP, -96);
		a64_stp_x(&t, 19, 20, SP, 16);
		a64_stp_x(&t, 21, 22, SP, 32);
		a64_stp_x(&t, 23, 24, SP, 48);
		a64_stp_x(&t, 25, 26, SP, 64);
		a64_stp_x(&t, 27, 28, SP, 80);
		a64_mov_x(&t, XS, 0);
		a64_mov_x(&t, XU, 1);
		a64_ldr_w(&t, 9, XS, OFF(bank));
		a64_add_x_lsl(&t, XB, XS, 9, 2);
		a64_eor_w_imm(&t, 9, 9, 32);
		a64_add_x_lsl(&t, XA, XS, 9, 2);
		a64_mov_x_imm(&t, XR, (uintptr_t) RISC_RAM);
		a64_br(&t, 2);
		RISC_NAME(JitExitCode) = t.p;
		a64_ldp_x(&t, 19, 20, SP, 16);
		a64_ldp_x(&t, 21, 22, SP, 32);
		a64_ldp_x(&t, 23, 24, SP, 48);
		a64_ldp_x(&t, 25, 26, SP, 64);
		a64_ldp_x(&t, 27, 28, SP, 80);
		a64_ldp_x_post(&t, 29, 30, SP, 96);
		a64_ret(&t);
#endif
		codeMemRun();
		codeMemFlush((char*) RISC_NAME(JitCode), (char*) t.p);
		RISC_NAME(JitEnter) = (void (*)(struct Risc*, u64, const void*)) (void*) RISC_NAME(JitCode);
		RISC_NAME(JitBase) = RISC_NAME(JitNext) = t.p;
	}
	u32 const last = RISC_RAM_BASE + RISC_RAM_SIZE;
	// The multiply flag may be set from before the block: its first instruction clears it.
	codeMemWrite();
	JX x = { .e = { .p = RISC_NAME(JitNext), .end = RISC_NAME(JitEnd) }, .mac = true };
	struct A64* e = &x.e;
	a64ins* const begin = e->p;
	a64ins* entry = begin;
	// A loop's head leaves for the run loop, before it does anything, the first time it is come to in a
	// turn (see Heads).
	b->head = RISC_NAME(IsHead)(start);
	if (b->head) {
		a64_mov_x_imm(e, 10, (uintptr_t) &RISC_NAME(HeadsOn));
		a64_ldr_w(e, 9, 10, 0);
		a64ins* const on = a64_cbz_w(e, 9);
		RISC_NAME(JitLeave)(&x, start, 0, false);
		a64_patch(on, e->p);
	}
	u32 pc = start, reach = start;  // reach: past the last word read
	u32 jumpAt = 0, jumpTo = 0;     // a relative jump's, for Spans
	bool ended = false;
	b->idle = false;
	// Outside Fast compiled code ends a turn where the interpreter would (JitStop), and a jump to itself
	// is gone round like any other block.
	bool const exact = RISC_MODE != MODE_FAST;
again:
	for (unsigned count = 0; count < JIT_MAX && !ended; count++) {
		// An instruction that doesn't all fit in the RAM is the interpreter's.
		if (pc + 6 > last) {
			break;
		}
		u32 const op = RISC_NAME(Fetch)(pc), code = op >> 10;
		u32 imm = 0;
		u32 const words = RISC_NAME(JitLength)(pc, op, &imm);
		for (u32 w = 0; w < words; w++) {
			RISC_NAME(Code)[RAM_INDEX(pc + 2 * w)] = CODE_JIT;
		}
		reach = pc + 2 * words > reach ? pc + 2 * words : reach;
		if (x.free) {
			x.next = count + 1 < x.stopCount ? x.stops[count + 1] : NULL;
		} else if (exact && count) {
			x.stops[count] = e->p;
			x.most = x.ticks;
			x.stopCount = count + 1;
			RISC_NAME(JitStop)(&x, pc);
		}
		if (code != 52 && code != 53) {
			RISC_NAME(JitIssue)(&x, op);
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
			RISC_NAME(Code)[RAM_INDEX(slotAt + 2 * w)] = CODE_JIT;
		}
		reach = slotAt + 2 * slotWords > reach ? slotAt + 2 * slotWords : reach;
		u32 const relative = slotAt + (u32) (((i32) (op << 22) >> 27) * 2);
		if (x.mac) {
			a64_str_w(e, WZR, XS, OFF(mac));
			x.mac = false;
		}
		RISC_NAME(JitIssue)(&x, op);
		u32 const jumpPend = x.pend;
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
		b->idle = !exact && pc == start && code == 53 && !cc && relative == start && slot >> 10 == 57;
		if (code == 53) {
			jumpAt = pc;
			jumpTo = relative;
		}
		u32 const slotCode = slot >> 10;
		// A jump after a jump does nothing when the first is taken, and is a jump of its own (the
		// interpreter's, or another block's) when it isn't.
		bool const pair = slotCode == 52 || slotCode == 53;
		u32 const before = x.ticks;
		bool const macBefore = x.mac;
		// Outside Fast a jump not taken is a step of its own for the interpreter, the instruction after
		// it the next step (with the turn's end and interrupts looked at in between): the block ends
		// there, at the instruction after it.
		a64ins* const notExact = exact ? a64_cbz_w(e, XT) : NULL;
		x.slot = true;
		RISC_NAME(JitIssue)(&x, slot);
		if (pair) {
			x.ticks += RISC_T_PLAIN;
		} else {
			RISC_NAME(JitInstruction)(&x, slot, slotAt, slotImm, slotWords);
		}
		RISC_NAME(JitPend)(&x);
		a64ins* const not = exact ? NULL : a64_cbz_w(e, XT);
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
		RISC_NAME(JitGoOn)(&x, relative, code == 52);
		if (exact) {
			a64_patch(notExact, e->p);
			x.slot = false;
			x.ticks = before;
			x.pend = jumpPend;
			x.mac = macBefore;
			RISC_NAME(JitPend)(&x);
			pc = slotAt;
			ended = true;
			continue;
		}
		a64_patch(not, e->p);
		// Not taken: a store after it that wrote the PC or the flags ends the block as it left things.
		x.slot = false;
		if ((slotCode >= 45 && slotCode <= 50) || slotCode == 60 || slotCode == 61) {
			RISC_NAME(JitExitCheck)(&x, 0);
		}
		if (pair) {
			x.ticks = before;
			x.pend = jumpPend;
			RISC_NAME(JitPend)(&x);
			pc = slotAt;
			ended = true;
			continue;
		}
		pc = slotAt + 2 * slotWords;
		ended = true;
	}
	if (pc == start) {
		codeMemRun();
		return false;
	}
	// The end of the run: on into the block after it.
	RISC_NAME(JitPend)(&x);
	a64_mov_w_imm(e, 9, pc);
	a64_str_w(e, 9, XS, OFF(pc));
	a64_ldr_x(e, 9, XS, OFF(clock));
	a64_add_x_imm(e, 9, 9, x.ticks);
	a64_str_x(e, 9, XS, OFF(clock));
	RISC_NAME(JitGoOn)(&x, pc, false);
	// Balanced: the clock is looked at before each instruction only when the turn may end in the block. With
	// time for all of it (and the first instruction's wait, two ticks at most), it is run by code that looks once.
	if (RISC_MODE == MODE_BALANCED && !x.free && x.stopCount > 2) {
		x.free = true;
		entry = e->p;
		a64_ldr_x(e, 9, XS, OFF(clock));
		a64_add_x_imm(e, 9, 9, x.most + 2);
		a64_cmp_x(e, 9, XU);
		a64_patch(a64_bcond(e, A64_HS), begin);
		x.ticks = x.pend = 0;
		x.issued = x.slot = false;
		x.mac = true;
		pc = start;
		ended = false;
		goto again;
	}
	for (unsigned i = 0; i < x.exitCount; i++) {
		a64_patch(x.exits[i], RISC_NAME(JitExitCode));
	}
	if (e->full) {
		// Out of room: everything is dropped, and this block compiled again (JitRun).
		RISC_NAME(JitFull) = true;
		RISC_NAME(JitDirty) = true;
		codeMemRun();
		return false;
	}
	codeMemRun();
	codeMemFlush((char*) begin, (char*) e->p);
	RISC_NAME(JitNext) = e->p;
	b->code = (const void*) entry;
	RISC_NAME(Go)[(start - RISC_RAM_BASE) >> 1] = b->idle ? NULL : b->code;
	// (One to below the RAM is no loop here.)
	if (!(jumpAt && jumpTo >= RISC_RAM_BASE && jumpTo <= start && jumpAt - jumpTo <= SPAN_BYTES && !b->idle)) {
		jumpTo = jumpAt = 0;
	}
	RISC_NAME(JitSetAside)(start, reach, b, jumpTo, jumpAt);
	if (jumpAt) {
		RISC_NAME(SpanAdd)(jumpTo, jumpAt);
	}
	return true;
}

// A wait found is carried on into the turns after it. When it is found, with a whole round to go
// before the turn ends, every place the round read is kept with what it held. The next turn begins
// where that one ended; if nothing outside has changed the processor since (Touched), its code is
// unchanged and every place the round reads holds what it did, the wait goes round
// the same way: the clock is moved on by whole rounds before the turn is run as usual, and the turn
// ends where running every round would have ended it. One turn that isn't so drops it.
static u64 RISC_NAME(WaitRound);       // the wait kept, or 0
static bool RISC_NAME(WaitPassed);     // it was gone on with in this turn
static u32 RISC_NAME(WaitTouched);     // Touched when the last turn ended
static struct Risc RISC_NAME(Seen);     // the processor where a probe began
static u64 RISC_NAME(WaitLate);        // how much longer the probe's round took than those after it

// A turn begun: the wait kept gone on with, if nothing it depends on has changed.
static void RISC_NAME(WaitTurn)(u64 until) {
	u64 const round = RISC_NAME(WaitRound);
	RISC_NAME(WaitPassed) = false;
	RISC_NAME(WaitRound) = 0;
	if (!round || RISC_MODE != MODE_FAST || RISC_NAME(JitDirty) || RISC_NAME(JitOff) || CHIP.clock >= until ||
		RISC_NAME(Touched) != RISC_NAME(WaitTouched)) {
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

// A turn over: where the count of outside changes stands kept if the wait was gone on with, else the
// wait dropped.
static void RISC_NAME(WaitTurnEnd)(void) {
	if (RISC_NAME(WaitPassed) && RISC_NAME(WaitRound)) {
		RISC_NAME(WaitTouched) = RISC_NAME(Touched);
	} else {
		RISC_NAME(WaitRound) = 0;
	}
}

// An interrupt that would be taken before the next instruction were it not for a multiply just done.
static inline bool RISC_NAME(Takeable)(void) {
	u32 enabled = CHIP.flags >> 4 & 0x1f;
	if (RISC_DSP) {
		enabled |= CHIP.flags >> 11 & 0x20;
	}
	return (CHIP.latch & enabled) && !(CHIP.flags & RISC_IMASK);
}

// Goes round from a head in the interpreter, noting what it reads, until it comes back there as it
// was, then puts the processor back as it found it: nothing it did is kept, so where the turn ends is
// where compiled code would end it. It stops before anything that stores or would let an interrupt be
// taken, and at a load from outside the chip's RAM, which is not made (see LoadOut). The round's ticks
// if it came back (NoteFailed says whether what it read was all noted), else 0.
static NOINLINE u64 RISC_NAME(Probe)(void) {
	u32 const at = CHIP.pc, exit = RISC_NAME(Exit);
	bool back = false;
	memcpy(&RISC_NAME(Seen), &CHIP, sizeof(CHIP));
	RISC_NAME(WaitReads) = 0;
	RISC_NAME(NoteFailed) = false;
	RISC_NAME(Outside) = 0;
	RISC_NAME(Exit) = 0;  // what set it before the probe has been seen to (an interrupt raised between turns)
	RISC_NAME(Noting) = true;
	for (unsigned steps = 0; steps < PROBE_STEPS; steps++) {
		u32 const op = RISC_NAME(Fetch)(CHIP.pc), code = op >> 10;
		if (RISC_NAME(JitStores)(code) || ((code == 52 || code == 53) && RISC_NAME(JitStores)(RISC_NAME(Fetch)(CHIP.pc + 2) >> 10)) ||
			RISC_NAME(Takeable)()) {
			break;
		}
		RISC_NAME(Step)();
		if (RISC_NAME(Outside) || RISC_NAME(Exit) || CHIP.fw) {
			break;
		}
		// Back as it was but for what the code before the loop left in the pipeline, which only the
		// first instruction waits on: a round after this one begins as this one ends.
		if (CHIP.pc == at && !memcmp(&CHIP, &RISC_NAME(Seen), offsetof(struct Risc, pend))) {
			back = true;
			break;
		}
	}
	RISC_NAME(Noting) = false;
	u32 const first = RISC_NAME(Fetch)(at);
	u64 const round = back ? CHIP.clock - RISC_NAME(Seen).clock - RISC_NAME(Stall)(RISC_NAME(Seen).pend, first) +
								 RISC_NAME(Stall)(CHIP.pend, first)
						   : 0;
	u64 const took = CHIP.clock - RISC_NAME(Seen).clock;
	RISC_NAME(WaitLate) = back && took > round ? took - round : 0;
	memcpy(&CHIP, &RISC_NAME(Seen), sizeof(CHIP));
	RISC_NAME(Exit) = exit;
	return round;
}

// The wait just found, with its reads in WaitRead if noted, passed over: the clock moved on by the
// rounds that end before until, if there is a whole one to spare. true: it moved. The first round may
// wait longer on the pipeline than the rest, and every end after it is later by that (WaitLate): one
// that is then at until ends the turn, so the clock isn't moved to where it would be gone past.
static bool RISC_NAME(WaitSkip)(u64 round, bool noted, u64 until) {
	u64 const from = CHIP.clock;
	u64 const late = RISC_NAME(WaitLate);
	if (from + late + 2 * round >= until) {
		return false;
	}
	CHIP.clock = from + (until - 1 - from - late) / round * round;
	if (noted) {
		RISC_NAME(WaitRound) = round;
		RISC_NAME(WaitPassed) = true;
	}
	return true;
}

// The block at pc compiled again when next it is come to: it becomes a head, or stops being one.
static void RISC_NAME(HeadRecompile)(u32 pc) {
	u32 const at = (pc - RISC_RAM_BASE) >> 1;
	RISC_NAME(Blocks)[at].code = NULL;
	RISC_NAME(Go)[at] = NULL;
	for (u32 i = 0; i < RISC_NAME(LinkCount);) {
		if (RISC_NAME(LinkTarget)[i] == pc) {
			RISC_NAME(JitUnlink)(RISC_NAME(Links)[i]);
			RISC_NAME(LinkCount)--;
			RISC_NAME(Links)[i] = RISC_NAME(Links)[RISC_NAME(LinkCount)];
			RISC_NAME(LinkTarget)[i] = RISC_NAME(LinkTarget)[RISC_NAME(LinkCount)];
		} else {
			i++;
		}
	}
}

// At a head, first in the turn: a probe, unless the last ones there found no wait. true: the clock
// moved on.
static NOINLINE bool RISC_NAME(JitLook)(u64 until) {
	struct RISC_NAME(Head)* h = NULL;
	for (unsigned i = 0; i < HEADS; i++) {
		if (RISC_NAME(Heads)[i].at == CHIP.pc) {
			h = &RISC_NAME(Heads)[i];
		}
	}
	if (!h) {
		return false;
	}
	if (h->wait) {
		h->wait--;
		return false;
	}
	// Not when the turn hasn't room for the rounds of the wait last found here, as it couldn't be passed
	// over.
	if (CHIP.clock + 2 * (u64) h->round >= until) {
		return false;
	}
	h->probes++;
	u64 const round = RISC_NAME(Probe)();
	if (round) {
		h->skips++;
		h->fails = 0;
		h->round = round > 0xffffffffu ? 0xffffffffu : (u32) round;
		return RISC_NAME(WaitSkip)(round, !RISC_NAME(NoteFailed), until);
	}
	h->fails += h->fails < 6;
	h->wait = (u8) ((1u << h->fails) - 1);
	if (h->probes >= HEAD_GIVE_UP && !h->skips) {
		u32 const pc = h->at;
		RISC_NAME(Rejected)[RISC_NAME(RejectedNext)] = pc;
		RISC_NAME(RejectedNext) = (RISC_NAME(RejectedNext) + 1) % HEADS;
		*h = (struct RISC_NAME(Head)) { 0 };
		RISC_NAME(HeadCount)--;
		RISC_NAME(HeadRecompile)(pc);
	}
	return false;
}

// A turn ended inside the span at k - 1 (0xff: not looked up yet). Often enough in a frame, and its
// head becomes a head.
static NOINLINE void RISC_NAME(SpanHit)(u32 pc, u32 k) {
	u32 const at = (pc - RISC_RAM_BASE) >> 1;
	if (k == 0xff) {
		k = 0;
		for (unsigned i = 0; i < SPANS; i++) {
			const struct RISC_NAME(Span)* s = &RISC_NAME(Spans)[i];
			if (s->head && pc >= s->head && pc <= s->end) {
				k = i + 1;
				break;
			}
		}
		RISC_NAME(SpanOf)[at] = (u8) k;
		if (!k) {
			return;
		}
	}
	struct RISC_NAME(Span)* s = &RISC_NAME(Spans)[k - 1];
	if (s->frame != jag.tom.frames) {
		s->frame = jag.tom.frames;
		s->hits = 0;
	}
	if (++s->hits != SPAN_NOMINATE || RISC_NAME(IsHead)(s->head)) {
		return;
	}
	for (unsigned i = 0; i < HEADS; i++) {
		if (RISC_NAME(Rejected)[i] == s->head) {
			return;
		}
	}
	unsigned slot = 0;
	for (unsigned i = 1; i < HEADS; i++) {
		if (RISC_NAME(Heads)[i].skips < RISC_NAME(Heads)[slot].skips) {
			slot = i;
		}
	}
	u32 const old = RISC_NAME(Heads)[slot].at;
	RISC_NAME(Heads)[slot] = (struct RISC_NAME(Head)) { .at = s->head };
	RISC_NAME(HeadCount) += !old;
	if (old) {
		RISC_NAME(HeadRecompile)(old);
	}
	RISC_NAME(HeadRecompile)(s->head);
}

// A turn over at pc.
static inline void RISC_NAME(SpanTurnEnd)(void) {
	if (RISC_NAME(InRam)(CHIP.pc) && RISC_NAME(Running)()) {
		u32 const k = RISC_NAME(SpanOf)[(CHIP.pc - RISC_RAM_BASE) >> 1];
		if (UNLIKELY(k)) {
			RISC_NAME(SpanHit)(CHIP.pc, k);
		}
	}
}

// Everything known of loops forgotten (the processor reset).
static void RISC_NAME(WaitsForget)(void) {
	memset(RISC_NAME(Spans), 0, sizeof(RISC_NAME(Spans)));
	memset(RISC_NAME(SpanOf), 0, sizeof(RISC_NAME(SpanOf)));
	memset(RISC_NAME(Heads), 0, sizeof(RISC_NAME(Heads)));
	memset(RISC_NAME(Rejected), 0, sizeof(RISC_NAME(Rejected)));
	RISC_NAME(SpanNext) = RISC_NAME(HeadCount) = RISC_NAME(RejectedNext) = RISC_NAME(HeadsOn) = 0;
	RISC_NAME(WaitRound) = 0;
}

// Runs compiled code from the PC, if it is in the RAM, until the turn is over or something needs the
// run loop. false: the interpreter does an instruction instead.
static bool RISC_NAME(JitRun)(u64 until) {
	if (RISC_NAME(JitOff) || RISC_NAME(Interpreted) || RISC_NAME(PlainAsked) || !RISC_NAME(InRam)(CHIP.pc)) {
		return false;
	}
	if (RISC_NAME(JitDirty)) {
		RISC_NAME(JitFlush)();
	}
	struct RISC_NAME(JitBlock)* b = &RISC_NAME(Blocks)[(CHIP.pc - RISC_RAM_BASE) >> 1];
	if (!b->code && !RISC_NAME(JitRevive)(CHIP.pc, b) && !RISC_NAME(JitCompile)(CHIP.pc, b)) {
		RISC_NAME(LinkFrom) = NULL;
		// Out of room: from the start of the buffer, now, and not an instruction later.
		return RISC_NAME(JitFull) && RISC_NAME(JitRun)(until);
	}
	// The exit that came here linked to this block (a jump to itself: to the run loop, so it doesn't ask
	// again).
	if (RISC_NAME(LinkFrom)) {
		if (RISC_NAME(LinkTo) == CHIP.pc && RISC_NAME(LinkCount) < JIT_LINKS && !RISC_NAME(JitDirty)) {
			a64_link(RISC_NAME(LinkFrom), b->idle ? (const void*) RISC_NAME(JitExitCode) : b->code);
			RISC_NAME(Links)[RISC_NAME(LinkCount)] = RISC_NAME(LinkFrom);
			RISC_NAME(LinkTarget)[RISC_NAME(LinkCount)++] = CHIP.pc;
		}
		RISC_NAME(LinkFrom) = NULL;
	}
	if (b->idle) {
		// Gone on to past the turn's end (CodeStored): once round is all that is left of it.
		if (CHIP.clock >= until) {
			return false;
		}
		CHIP.mac = 0;
		CHIP.clock = until;
		return true;
	}
	if (UNLIKELY(b->head) && RISC_NAME(HeadsOn)) {
		RISC_NAME(HeadsOn) = 0;
		if (RISC_NAME(JitLook)(until)) {
			return true;
		}
		// No longer a head: its block compiled without the check, and run from here. An instruction by the
		// interpreter first would put the blocks after it, and so the turn's end, elsewhere.
		if (!b->code) {
			return RISC_NAME(JitRun)(until);
		}
	}
	RISC_NAME(Exit) = 0;
	RISC_NAME(JitEnter)(&CHIP, until, b->code);
	// A flags store ended the block: the instruction after it is the interpreter's.
	if (CHIP.fw == 1) {
		CHIP.fw = 2;
	}
	return true;
}

#undef JX
#undef OFF
