/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * a64emit.h's operations as 32-bit ARM (ARMv7) code, as many as riscjit.inc uses, so the recompiler
 * written for AArch64 runs there as it is. Each AArch64 register it names is an ARM one (A32A64Map);
 * r10 is scratch. An X register is a W one but for x9 and x10 when they hold a clock: their high halves
 * are r1 and r2, which are otherwise only the second and third arguments of a call. The other clock,
 * x26 (where the turn ends), is on the stack. An address is 32 bits, so it is moved and tested as a
 * W register is, and loaded and stored by operations of its own (a64_str_ptr, a64_ldr_ptr_reg).
 *
 * The conditions and what a compare, TST, ADDS and SUBS leave for them are AArch64's. ADD and SUB of an
 * X register, CBZ, CBNZ and TBNZ change the flags here, which they don't there. */
#ifndef A32A64_H
#define A32A64_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

#include "a32/emit.h"
#include "codemem.h"

typedef uint8_t a64ins;  // code is counted in bytes

struct A64 {
	union {
		struct Emitter a;
		struct {
			uint8_t* start;
			uint8_t* p;    // next instruction
			uint8_t* end;  // the buffer's end
		};
	};
	bool full;
};

enum { A64_EQ = C_EQ, A64_NE = C_NE, A64_HS = C_HS, A64_LO = C_LO, A64_MI = C_MI };
enum { WZR = 31 };
enum { A32_S = R10, A32_FRAME = 12, A32_SAVED = 9 * 4 };

// x0 to x2, x9 to x12, x19 (the processor), x22 (its registers), x24 (its RAM), x25 (the other bank's
// registers), x28 and x29.
static const int8_t A32A64Map[32] = {
	R0, R1, R2, -1, -1, -1, -1, -1, -1, R3, R12, LR, R11, -1, -1, -1, -1, -1, -1, R4, -1, -1, R5, -1, R6, R7, -1, -1, R8, R9, -1, -1
};
// Where code goes once the buffer is full (the block is dropped; its branches are patched here).
static uint8_t A32Sink[256];

// The emitter, with room for one operation (else the sink).
static inline struct Emitter* A32(struct A64* e)
{
	// (Once full it stays in the sink, wherever the recompiler has put p back to.)
	bool const sunk = e->p >= A32Sink && e->p + 32 <= A32Sink + sizeof(A32Sink);
	if (e->full ? !sunk : e->p + 32 > e->end) {
		e->full = true;
		e->p = A32Sink;
		e->end = A32Sink + sizeof(A32Sink);
	}
	return &e->a;
}

// A register that has no ARM one is a fault of the recompiler's.
static inline int a32Reg(int r)
{
	if (A32A64Map[r] < 0) {
		abort();
	}
	return A32A64Map[r];
}

// The high half of a clock.
static inline int a32High(int r)
{
	if (r != 9 && r != 10) {
		abort();
	}
	return r == 9 ? R1 : R2;
}

// ---- Moves
static inline void a64_mov_w_imm(struct A64* e, int rd, uint32_t v) { aMovI(A32(e), a32Reg(rd), v); }
static inline void a64_mov_x_imm(struct A64* e, int rd, uintptr_t v) { aMovI(A32(e), a32Reg(rd), (uint32_t) v); }
static inline void a64_mov_w(struct A64* e, int rd, int rm) { aMov(A32(e), a32Reg(rd), a32Reg(rm)); }
static inline void a64_mvn_w(struct A64* e, int rd, int rm) { aDpR(A32(e), C_AL, D_MVN, false, a32Reg(rd), 0, a32Reg(rm), S_LSL, 0); }
static inline void a64_uxth_w(struct A64* e, int rd, int rn) { aExtend(A32(e), X_UXTH, a32Reg(rd), a32Reg(rn)); }
static inline void a64_sxth_w(struct A64* e, int rd, int rn) { aExtend(A32(e), X_SXTH, a32Reg(rd), a32Reg(rn)); }
static inline void a64_cset_w(struct A64* e, int rd, int cond)
{
	struct Emitter* const a = A32(e);
	aDpI(a, C_AL, D_MOV, false, a32Reg(rd), 0, 0);
	aDpI(a, cond, D_MOV, false, a32Reg(rd), 0, 1);
}

// ---- Arithmetic and logic
static inline void a32Op(struct A64* e, int op, bool s, int rd, int rn, int rm)
{
	aDpR(A32(e), C_AL, op, s, a32Reg(rd), a32Reg(rn), a32Reg(rm), S_LSL, 0);
}
static inline void a32OpI(struct A64* e, int op, bool s, int rd, int rn, uint32_t v)
{
	struct Emitter* const a = A32(e);
	if (immEncode(v) >= 0) {
		aDpI(a, C_AL, op, s, a32Reg(rd), a32Reg(rn), v);
	} else {
		aMovI(a, A32_S, v);
		aDpR(a, C_AL, op, s, a32Reg(rd), a32Reg(rn), A32_S, S_LSL, 0);
	}
}
static inline void a64_add_w(struct A64* e, int rd, int rn, int rm) { a32Op(e, D_ADD, false, rd, rn, rm); }
static inline void a64_adds_w(struct A64* e, int rd, int rn, int rm) { a32Op(e, D_ADD, true, rd, rn, rm); }
static inline void a64_sub_w(struct A64* e, int rd, int rn, int rm) { a32Op(e, D_SUB, false, rd, rn, rm); }
static inline void a64_subs_w(struct A64* e, int rd, int rn, int rm) { a32Op(e, D_SUB, true, rd, rn, rm); }
static inline void a64_and_w(struct A64* e, int rd, int rn, int rm) { a32Op(e, D_AND, false, rd, rn, rm); }
static inline void a64_orr_w(struct A64* e, int rd, int rn, int rm) { a32Op(e, D_ORR, false, rd, rn, rm); }
static inline void a64_eor_w(struct A64* e, int rd, int rn, int rm) { a32Op(e, D_EOR, false, rd, rn, rm); }
static inline void a64_add_w_imm(struct A64* e, int rd, int rn, uint32_t v) { a32OpI(e, D_ADD, false, rd, rn, v); }
static inline void a64_adds_w_imm(struct A64* e, int rd, int rn, uint32_t v) { a32OpI(e, D_ADD, true, rd, rn, v); }
static inline void a64_sub_w_imm(struct A64* e, int rd, int rn, uint32_t v) { a32OpI(e, D_SUB, false, rd, rn, v); }
static inline void a64_subs_w_imm(struct A64* e, int rd, int rn, uint32_t v) { a32OpI(e, D_SUB, true, rd, rn, v); }
static inline void a64_and_w_imm(struct A64* e, int rd, int rn, uint32_t v) { a32OpI(e, D_AND, false, rd, rn, v); }
static inline void a64_eor_w_imm(struct A64* e, int rd, int rn, uint32_t v) { a32OpI(e, D_EOR, false, rd, rn, v); }
static inline void a64_cmp_w_imm(struct A64* e, int rn, uint32_t v) { aDpI(A32(e), C_AL, D_CMP, true, 0, a32Reg(rn), v); }
static inline void a64_tst_w(struct A64* e, int rn, int rm) { aDpR(A32(e), C_AL, D_TST, true, 0, a32Reg(rn), a32Reg(rm), S_LSL, 0); }
static inline void a64_mul_w(struct A64* e, int rd, int rn, int rm) { aMul(A32(e), false, a32Reg(rd), a32Reg(rn), a32Reg(rm)); }
// (A shift by nothing: LSR, ASR and ROR by 0 mean something else.)
static inline void a32Shift(struct A64* e, int type, int rd, int rn, unsigned n)
{
	aDpR(A32(e), C_AL, D_MOV, false, a32Reg(rd), 0, a32Reg(rn), n ? type : S_LSL, (int) n);
}
static inline void a64_lsl_w_imm(struct A64* e, int rd, int rn, unsigned n) { a32Shift(e, S_LSL, rd, rn, n); }
static inline void a64_lsr_w_imm(struct A64* e, int rd, int rn, unsigned n) { a32Shift(e, S_LSR, rd, rn, n); }
static inline void a64_asr_w_imm(struct A64* e, int rd, int rn, unsigned n) { a32Shift(e, S_ASR, rd, rn, n); }
static inline void a64_ror_w_imm(struct A64* e, int rd, int rn, unsigned n) { a32Shift(e, S_ROR, rd, rn, n); }
// UBFX: the bits from immr to imms.
static inline void a64_ubfm_w(struct A64* e, int rd, int rn, unsigned immr, unsigned imms)
{
	aUbfx(A32(e), a32Reg(rd), a32Reg(rn), (int) immr, (int) (imms - immr + 1));
}

// ---- Clocks
static inline void a32ClockI(struct A64* e, int rd, int rn, uint32_t v, bool sub)
{
	a32OpI(e, sub ? D_SUB : D_ADD, true, rd, rn, v);
	aDpI(A32(e), C_AL, sub ? D_SBC : D_ADC, false, a32High(rd), a32High(rn), 0);
}
static inline void a64_add_x_imm(struct A64* e, int rd, int rn, uint32_t v) { a32ClockI(e, rd, rn, v, false); }
static inline void a64_sub_x_imm(struct A64* e, int rd, int rn, uint32_t v) { a32ClockI(e, rd, rn, v, true); }
// (rm is a W register's number.)
static inline void a64_add_x(struct A64* e, int rd, int rn, int rm)
{
	a32Op(e, D_ADD, true, rd, rn, rm);
	aDpI(A32(e), C_AL, D_ADC, false, a32High(rd), a32High(rn), 0);
}
static inline void a64_ldr_x(struct A64* e, int rt, int rn, uint32_t off)
{
	struct Emitter* const a = A32(e);
	aLdr(a, a32Reg(rt), a32Reg(rn), (int32_t) off);
	aLdr(a, a32High(rt), a32Reg(rn), (int32_t) off + 4);
}
static inline void a64_str_x(struct A64* e, int rt, int rn, uint32_t off)
{
	struct Emitter* const a = A32(e);
	aStr(a, a32Reg(rt), a32Reg(rn), (int32_t) off);
	aStr(a, a32High(rt), a32Reg(rn), (int32_t) off + 4);
}
// A clock against where the turn ends, x26, for HS or LO after it.
static inline void a64_cmp_x(struct A64* e, int rn, int rm)
{
	if (rm != 26) {
		abort();
	}
	struct Emitter* const a = A32(e);
	aLdr(a, A32_S, SP, 0);
	aDpR(a, C_AL, D_CMP, true, 0, a32Reg(rn), A32_S, S_LSL, 0);
	aLdr(a, A32_S, SP, 4);
	aDpR(a, C_AL, D_SBC, true, A32_S, a32High(rn), A32_S, S_LSL, 0);
}

// ---- Loads and stores
static inline void a64_ldr_w(struct A64* e, int rt, int rn, uint32_t off) { aLdr(A32(e), a32Reg(rt), a32Reg(rn), (int32_t) off); }
static inline void a64_str_w(struct A64* e, int rt, int rn, uint32_t off)
{
	struct Emitter* const a = A32(e);
	if (rt == WZR) {
		aDpI(a, C_AL, D_MOV, false, A32_S, 0, 0);
	}
	aStr(a, rt == WZR ? A32_S : a32Reg(rt), a32Reg(rn), (int32_t) off);
}
static inline void a64_ldr_w_reg_lsl2(struct A64* e, int rt, int rn, int rm) { aMemR(A32(e), true, false, a32Reg(rt), a32Reg(rn), a32Reg(rm), 2); }
static inline void a64_str_w_reg_lsl2(struct A64* e, int rt, int rn, int rm) { aMemR(A32(e), false, false, a32Reg(rt), a32Reg(rn), a32Reg(rm), 2); }
static inline void a64_ldrb_w_reg(struct A64* e, int rt, int rn, int rm) { aMemR(A32(e), true, true, a32Reg(rt), a32Reg(rn), a32Reg(rm), 0); }
static inline void a64_str_ptr(struct A64* e, int rt, int rn) { a64_str_w(e, rt, rn, 0); }
static inline void a64_ldr_ptr_reg(struct A64* e, int rt, int rn, int rm) { a64_ldr_w_reg_lsl2(e, rt, rn, rm); }

// ---- Branches. Forward branches are emitted with offset 0 and patched with a64_patch().
static inline a64ins* a64_bcond(struct A64* e, int cond) { return aB(A32(e), cond, NULL); }
static inline a64ins* a64_b(struct A64* e) { return aB(A32(e), C_AL, NULL); }
static inline a64ins* a32Test(struct A64* e, int op, int rt, uint32_t v, int cond)
{
	struct Emitter* const a = A32(e);
	aDpI(a, C_AL, op, true, 0, a32Reg(rt), v);
	return aB(a, cond, NULL);
}
static inline a64ins* a64_cbz_w(struct A64* e, int rt) { return a32Test(e, D_CMP, rt, 0, C_EQ); }
static inline a64ins* a64_cbnz_w(struct A64* e, int rt) { return a32Test(e, D_CMP, rt, 0, C_NE); }
static inline a64ins* a64_cbz_x(struct A64* e, int rt) { return a64_cbz_w(e, rt); }
static inline a64ins* a64_tbnz(struct A64* e, int rt, int bit) { return a32Test(e, D_TST, rt, 1u << bit, C_NE); }
static inline void a64_br(struct A64* e, int rn) { aBx(A32(e), a32Reg(rn)); }
static inline void a64_call_c(struct A64* e, int rn) { aBlx(A32(e), a32Reg(rn)); }
// Points the branch at `at` to `target` (once the buffer is full, neither need be in it: the block is dropped).
static inline void a64_patch(a64ins* at, const a64ins* target)
{
	bool const sunk = at >= A32Sink && at < A32Sink + sizeof(A32Sink), to = target >= A32Sink && target <= A32Sink + sizeof(A32Sink);
	if (at && sunk == to) {
		patchBranch(at, target);
	}
}

// A place a branch can be written into later (a64_link), a NOP until then.
enum { A32_NOP = 0xE1A00000 };
static inline void a32Put(a64ins* at, uint32_t ins)
{
	codeMemWrite();
	memcpy(at, &ins, sizeof(ins));
	codeMemRun();
	codeMemFlush((char*) at, (char*) at + sizeof(ins));
}
static inline a64ins* a64_link_site(struct A64* e) { return emitSite(A32(e), A32_NOP); }
static inline void a64_link(a64ins* at, const void* target) { a32Put(at, 0xEA000000 | branchField(at, target)); }
static inline void a64_unlink(a64ins* at) { a32Put(at, A32_NOP); }

static inline a64ins* a64_code_alloc(size_t size)
{
	void* const p = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC, CODEMEM_FLAGS, -1, 0);
	return p == MAP_FAILED ? NULL : (a64ins*) p;
}

// ---- The way in and out, called as void (*)(void* processor, uint64_t until, const void* block): bank is
// where the processor has its bank's first register's number (its registers are its first field).
static inline void a32Enter(struct A64* e, uint32_t bank, const void* ram)
{
	struct Emitter* const a = A32(e);
	aPush(a, 0x4FF0);  // r4 to r11 and the return address
	aDpI(a, C_AL, D_SUB, false, SP, SP, A32_FRAME);
	aStr(a, R2, SP, 0);
	aStr(a, R3, SP, 4);
	aMov(a, R4, R0);
	aLdr(a, R3, R4, (int32_t) bank);
	aDpR(a, C_AL, D_ADD, false, R5, R4, R3, S_LSL, 2);
	struct Emitter* const b = A32(e);
	aDpI(b, C_AL, D_EOR, false, R3, R3, 32);
	aDpR(b, C_AL, D_ADD, false, R7, R4, R3, S_LSL, 2);
	aMovI(b, R6, (uint32_t) (uintptr_t) ram);
	aLdr(b, R12, SP, A32_FRAME + A32_SAVED);
	aBx(b, R12);
}
static inline void a32Leave(struct A64* e)
{
	struct Emitter* const a = A32(e);
	aDpI(a, C_AL, D_ADD, false, SP, SP, A32_FRAME);
	aPop(a, 0x8FF0);
}

#endif
