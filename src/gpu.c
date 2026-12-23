/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Tom's graphics processor: the RISC processor of risc.inc with its 4K of RAM at F03000, its registers
// at F02100 and the blitter's at F02200 on its own 32-bit bus (all of them again 8000 higher).

#include "jag.h"

#include <string.h>

#define CHIP jag.gpu
#define RISC_DSP 0
#define RISC_NAME(x) gpu##x
#define RISC_RAM jag.gpuRam
#define RISC_RAM_BASE 0xf03000u
#define RISC_RAM_SIZE 0x1000u
#define RISC_MODE jag.mode
#define RISC_JIT
#define RISC_EXT_READ8(a) jagRead8((a), WHO_GPU)
#define RISC_EXT_READ16(a) jagRead16((a), WHO_GPU)
#define RISC_EXT_READ32(a) jagRead32((a), WHO_GPU)
#define RISC_EXT_WRITE8(a, v) jagWrite8((a), (v), WHO_GPU)
#define RISC_EXT_WRITE16(a, v) jagWrite16((a), (v), WHO_GPU)
#define RISC_EXT_WRITE32(a, v) jagWrite32((a), (v), WHO_GPU)

static inline bool gpuIsLocal(u32 a) {
	a &= ~0x8000u;
	return a >= 0xf02000 && a < 0xf04000;
}

static u32 gpuLocalRead(u32 a) {
	a &= ~0x8000u;
	if (a >= 0xf03000) {
		return gpuRamRead(a);
	}
	if (a >= 0xf02200 && a < 0xf022a0) {
		return blitRead32(a, WHO_GPU);
	}
	if (a >= 0xf02100 && a < 0xf02120) {
		return gpuRegRead((a - 0xf02100) >> 2);
	}
	return 0;
}

static void gpuLocalWrite(u32 a, u32 v) {
	a &= ~0x8000u;
	if (a >= 0xf03000) {
		gpuRamWrite(a, v);
	} else if (a >= 0xf02200 && a < 0xf022a0) {
		blitWrite32(a, v, WHO_GPU);
	} else if (a >= 0xf02100 && a < 0xf02120) {
		gpuRegWrite((a - 0xf02100) >> 2, v, true);
	}
}

static void gpuCpuInt(void) {
	tomInterrupt(INT_GPU);
}

// The bus from the 68000: the ticks it takes to hand it over, and those the 68000 loses giving it up.
#define RISC_T_HAND 8
#define RISC_T_CHARGE 7
#define RISC_T_TRANSFER 0
#define RISC_T_RISC_HAND 8
#include "risc.inc"

u16 gpuBusRead16(u32 a) {
	gpuTouched++;
	a &= ~0x8000u;
	u32 v = 0;
	if (a >= 0xf03000) {
		return gpuRamBusRead16(a);
	} else if (a >= 0xf02200 && a < 0xf022a0) {
		v = blitRead32(a & ~3u, WHO_M68K);
	} else if (a >= 0xf02100 && a < 0xf02120) {
		v = gpuRegRead((a - 0xf02100) >> 2);
	}
	return (u16) (a & 2 ? v : v >> 16);
}

// A register written a word at a time takes effect when its low word is written, and so does a long
// of the RAM (RamBusWrite16).
void gpuBusWrite16(u32 a, u16 v, u16 mask) {
	gpuTouched++;
	a &= ~0x8000u;
	u32 const shift = a & 2 ? 0 : 16, keep = ~((u32) mask << shift), put = (u32) (v & mask) << shift;
	if (a >= 0xf03000) {
		gpuRamBusWrite16(a, v, mask);
	} else if (a >= 0xf02200 && a < 0xf022a0) {
		u32* raw = &jag.blit.reg[(a - 0xf02200) >> 2];
		*raw = (*raw & keep) | put;
		if (a & 2) {
			blitWrite32(a & ~3u, *raw, WHO_M68K);
		}
	} else if (a >= 0xf02100 && a < 0xf02120) {
		u32 const reg = (a - 0xf02100) >> 2;
		CHIP.hold[reg] = (CHIP.hold[reg] & keep) | put;
		if (a & 2) {
			gpuRegWrite(reg, CHIP.hold[reg], false);
		}
	}
}
