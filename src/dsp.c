/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Jerry's digital signal processor: the RISC processor of risc.inc with its 8K of RAM at F1B000, its
// registers at F1A100, the serial port's at F1A148 and the wave table ROM at F1D000 on its own bus.

#include "jag.h"

#include <string.h>

#define CHIP jag.dsp
#define RISC_DSP 1
#define RISC_NAME(x) dsp##x
#define RISC_RAM jag.dspRam
#define RISC_RAM_BASE 0xf1b000u
#define RISC_RAM_SIZE 0x2000u
#define RISC_MODE jag.mode
#define RISC_JIT
#define RISC_EXT_READ8(a) jagRead8((a), WHO_DSP)
#define RISC_EXT_READ16(a) jagRead16((a), WHO_DSP)
#define RISC_EXT_READ32(a) jagRead32((a), WHO_DSP)
#define RISC_EXT_WRITE8(a, v) jagWrite8((a), (v), WHO_DSP)
#define RISC_EXT_WRITE16(a, v) jagWrite16((a), (v), WHO_DSP)
#define RISC_EXT_WRITE32(a, v) jagWrite32((a), (v), WHO_DSP)

static inline bool dspIsLocal(u32 a) {
	return a >= 0xf1a000 && a < 0xf1e000;
}

static u32 dspLocalRead(u32 a) {
	if (a >= 0xf1d000) {
		return (u32) jagWaveRom[(a & 0xfff) >> 2];
	}
	if (a >= 0xf1b000) {
		return dspRamRead(a);
	}
	if (a >= 0xf1a148 && a < 0xf1a158) {
		return jerrySerialRead(a);
	}
	if (a >= 0xf1a100 && a < 0xf1a124) {
		return dspRegRead((a - 0xf1a100) >> 2);
	}
	return 0;
}

static void dspLocalWrite(u32 a, u32 v) {
	if (a >= 0xf1d000) {
		return;
	}
	if (a >= 0xf1b000) {
		dspRamWrite(a, v);
	} else if (a >= 0xf1a148 && a < 0xf1a158) {
		jerrySerialWrite(a, v, WHO_DSP);
	} else if (a >= 0xf1a100 && a < 0xf1a124) {
		dspRegWrite((a - 0xf1a100) >> 2, v, true);
	}
}

static void dspCpuInt(void) {
	jerryInterrupt(JINT_DSP);
}

// The bus from the 68000: the ticks it takes to hand it over, and those the 68000 loses giving it up.
#define RISC_T_HAND 8
#define RISC_T_CHARGE 28
#define RISC_T_TRANSFER 6
#define RISC_T_RISC_HAND 8
#include "risc.inc"

u16 dspBusRead16(u32 a) {
	dspTouched++;
	if (a >= 0xf1b000 && a < 0xf1d000) {
		return dspRamBusRead16(a);
	}
	u32 const v = dspLocalRead(a & ~3u);
	return (u16) (a & 2 ? v : v >> 16);
}

// A register written a word at a time takes effect when its low word is written, and so does a long
// of the RAM (RamBusWrite16).
void dspBusWrite16(u32 a, u16 v, u16 mask) {
	dspTouched++;
	u32 const shift = a & 2 ? 0 : 16, keep = ~((u32) mask << shift), put = (u32) (v & mask) << shift;
	if (a >= 0xf1d000) {
		return;
	}
	if (a >= 0xf1b000) {
		dspRamBusWrite16(a, v, mask);
	} else if (a >= 0xf1a148 && a < 0xf1a158) {
		if (a & 2) {
			jerrySerialWrite(a & ~3u, v & mask, WHO_M68K);
		}
	} else if (a >= 0xf1a100 && a < 0xf1a124) {
		u32 const reg = (a - 0xf1a100) >> 2;
		if (reg < 8) {
			CHIP.hold[reg] = (CHIP.hold[reg] & keep) | put;
			if (a & 2) {
				dspRegWrite(reg, CHIP.hold[reg], false);
			}
		}
	}
}
