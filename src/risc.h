/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_JAG_RISC_H
#define ARQ_JAG_RISC_H

#include "common.h"

// The Jaguar's RISC processor, which Tom has as the GPU and Jerry as the DSP: its state. The
// instructions are in risc.inc, built once for each chip with that chip's memory and its few
// instructions of its own. Nothing here points outside, so it is saved and loaded as it stands.

struct Risc {
	u32 r[64];       // both register banks: bank 0 first
	u32 bank;        // where the bank in use starts in r: 0 or 32
	u32 pc;
	u32 fz, fc, fn;  // the ALU's zero, carry and negative flags, each 0 or 1
	u32 flags;       // the flags register's other bits (RISC_IMASK...), without the clear bits
	u32 latch;       // interrupts waiting, bit n for interrupt n
	u32 go;          // CTRL bit 0
	u32 single;      // CTRL bit 3: runs only one instruction for each SINGLE_GO
	u32 stepOnce;    // a SINGLE_GO not yet used
	u32 mtxc, mtxa;  // matrix control, and the address its next coefficient is read from
	u32 end;         // data organisation (written, not acted on: everything is big-endian)
	u32 hidata;      // the GPU's high long for LOADP and STOREP; the DSP's modulo mask
	u32 remain;      // the divider's remainder
	u32 divctrl;
	i64 acc;         // the multiply and accumulate result (40 bits of it on the DSP)
	// A store to its own flags register takes effect one instruction late: fw is 1 from the store to
	// the end of its instruction, 2 while the next one runs, and fwValue is what was written.
	u32 fw, fwValue;
	u32 mac;         // the last instruction was IMULTN or IMACN: no interrupt before the next
	u32 hold[8];     // the high word of a register being written a word at a time by the 68000
	// The same for its RAM, which the bus outside sees sixteen bits at a time: the last word written
	// at a long's low address, and the long a pair's first read brought, each with the long's address
	// (0: none).
	u32 busHold, busHoldAt, busRead, busReadAt;
	// What the last instruction left in the pipeline for the next (RISC_PEND_...): after all a wait's
	// round compares (Probe), as only the round's first instruction waits on it.
	u32 pend;
	u64 clock;       // the time it has reached, in system clock ticks
	u64 busSince;    // when its last access outside ended (jagCpuBus)
};

enum {
	RISC_IMASK = 1 << 3,
	RISC_REGPAGE = 1 << 14,
	RISC_DMAEN = 1 << 15,
	// The registers, as longs from the first.
	RISC_FLAGS = 0, RISC_MTXC, RISC_MTXA, RISC_END, RISC_PC, RISC_CTRL, RISC_HIDATA, RISC_REMAIN, RISC_MACHI,
	RISC_MOD = RISC_HIDATA,
};

#endif
