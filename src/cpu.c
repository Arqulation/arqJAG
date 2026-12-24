/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The 68000: Arqulators' core (cpu/m68k) built with the Jaguar's bus and clock. It is a file of its own because
// the core's instructions make one very large function, which is compiled once and left alone.

#include "jag.h"

#include <string.h>

#include "cpu.inc"

// Whether the 68000 takes address errors (cpufault.c): the frontend's choice, off unless asked for.
bool jagAddressErrors;

void cpuRun(u64 until) {
	if (UNLIKELY(jagAddressErrors)) {
		cpuRunFaults(until);
		return;
	}
	cpuLoop(until);
}

void cpuPower(void) {
	m68kPower();
	cpuFaultsInit();
}

// After a state is put back: the 68000's flags made what they can be.
void cpuLoaded(void) {
	m68kLoaded();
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
