/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The 68000 taking address errors, as the processor does: a word or long access, or an instruction,
// at an odd address. The Address Errors option runs this copy in place of cpu.c's, which leaves bit 0
// of such an address out and runs faster. Its instructions are functions of their own (M68K_SPLIT):
// with address errors the one function holding them all is more than the compiler can make in
// memory, and the split costs this copy a few per cent, which is why it is a copy.

#include "jag.h"

#include <setjmp.h>
#include <string.h>

// The access goes back to cpuRunFaults, and the next instruction takes the exception.
static jmp_buf faultJump;
#define M68K_ADDRESS_ERROR() longjmp(faultJump, 1)
#define M68K_SPLIT
#include "cpu.inc"

// This copy's own table of instructions, built as m68kPower builds it, the registers left alone: cpu.c
// powers the processor on, and both copies run the same registers.
static void (*const unusedPower)(void) __attribute__((unused)) = m68kPower;
void cpuFaultsInit(void) {
	if (!m68kOps[0x4e71].handler) {
		m68kBuildTable();
		for (u32 n = 0; n < 65536; ++n) {
			m68kOps[n].fast = m68kFastOf(m68kOps[n].handler, m68kOps[n].a, m68kOps[n].b);
		}
	}
}

// Apart from the setjmp, which keeps a function from being optimised freely.
static NOINLINE void cpuFaultLoop(u64 until) {
	cpuLoop(until);
}

void cpuRunFaults(u64 until) {
	setjmp(faultJump);
	cpuFaultLoop(until);
}
