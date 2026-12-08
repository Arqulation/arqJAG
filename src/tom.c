/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Tom, apart from its graphics processor and blitter: the registers at F00000, the video counters and
// their interrupt, the interrupt timer, the 68000's interrupt control, the colour table, the two line
// buffers, and the object processor that fills them a line at a time.
//
// A display line is two half lines of HP + 1 clock ticks. The object processor goes down its list at
// the start of a line, writing one line buffer while the other is shown; here the line it wrote is
// turned into the picture's row when the line ends, so what changed the colours or the mode during the
// line is in it.

#include "jag.h"

#include <string.h>

#define T jag.tom

// The manual has a graphics processor object act only on the line its YPOS names (or every line, for
// 7FF). A test program written for the machine leaves YPOS at 0 and needs the interrupt on whichever
// line the object processor comes to the object, so that is what is done; one builds the manual's rule
// to compare. docs/OPEN-QUESTIONS.md has this among the sources' disagreements.
#ifndef GPU_OBJECT_BY_LINE
#define GPU_OBJECT_BY_LINE 0
#endif

// The CRY colour table's red and green corners, from the Jaguar Technical Reference Manual's table as
// MAME carries it (src/mame/video/jaguar.c, BSD-3-Clause, Aaron Giles): a colour is these scaled by
// the intensity. Blue is red with its rows the other way up.
static const u8 cryRed[256] = {
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 34, 19, 0,
	68, 68, 68, 68, 68, 68, 68, 68, 68, 68, 68, 68, 64, 43, 21, 0,
	102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 102, 95, 71, 47, 23, 0,
	135, 135, 135, 135, 135, 135, 135, 135, 135, 135, 130, 104, 78, 52, 26, 0,
	169, 169, 169, 169, 169, 169, 169, 169, 169, 170, 141, 113, 85, 56, 28, 0,
	203, 203, 203, 203, 203, 203, 203, 203, 203, 183, 153, 122, 91, 61, 30, 0,
	237, 237, 237, 237, 237, 237, 237, 237, 230, 197, 164, 131, 98, 65, 32, 0,
	255, 255, 255, 255, 255, 255, 255, 255, 247, 214, 181, 148, 115, 82, 49, 17,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 235, 204, 173, 143, 112, 81, 51,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 227, 198, 170, 141, 113, 85,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 249, 223, 197, 171, 145, 119,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 248, 224, 200, 177, 153,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 252, 230, 208, 187,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 240, 221,
	255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
};
static const u8 cryGreen[256] = {
	0, 17, 34, 51, 68, 85, 102, 119, 136, 153, 170, 187, 204, 221, 238, 255,
	0, 19, 38, 57, 77, 96, 115, 134, 154, 173, 182, 211, 231, 250, 255, 255,
	0, 21, 43, 64, 86, 107, 129, 150, 172, 193, 215, 236, 255, 255, 255, 255,
	0, 23, 47, 71, 96, 119, 142, 166, 190, 214, 238, 255, 255, 255, 255, 255,
	0, 26, 52, 78, 104, 130, 156, 182, 208, 234, 255, 255, 255, 255, 255, 255,
	0, 28, 56, 85, 113, 141, 170, 198, 226, 255, 255, 255, 255, 255, 255, 255,
	0, 30, 61, 91, 122, 153, 183, 214, 244, 255, 255, 255, 255, 255, 255, 255,
	0, 32, 65, 98, 131, 164, 197, 230, 255, 255, 255, 255, 255, 255, 255, 255,
	0, 32, 65, 98, 131, 164, 197, 230, 255, 255, 255, 255, 255, 255, 255, 255,
	0, 30, 61, 91, 122, 153, 183, 214, 244, 255, 255, 255, 255, 255, 255, 255,
	0, 28, 56, 85, 113, 141, 170, 198, 226, 255, 255, 255, 255, 255, 255, 255,
	0, 26, 52, 78, 104, 130, 156, 182, 208, 234, 255, 255, 255, 255, 255, 255,
	0, 23, 47, 71, 96, 119, 142, 166, 190, 214, 238, 255, 255, 255, 255, 255,
	0, 21, 43, 64, 86, 107, 129, 150, 172, 193, 215, 236, 255, 255, 255, 255,
	0, 19, 38, 57, 77, 96, 115, 134, 154, 173, 182, 211, 231, 250, 255, 255,
	0, 17, 34, 51, 68, 85, 102, 119, 136, 153, 170, 187, 204, 221, 238, 255,
};

// The geometry of the line being made, worked out as each field starts.
static u32 displayFrom, displayTo;  // the picture's columns the line buffer is shown in

// Each colour's red, green and blue in 16-bit lanes, so that one multiply by the intensity makes all
// three products (none is over 16 bits, so none carries into the next lane).
static u64 cryLanes[256];

void tomInit(void) {
	for (u32 c = 0; c < 256; c++) {
		cryLanes[c] = (u64) cryRed[c] << 32 | (u64) cryGreen[c] << 16 | cryRed[c ^ 0xf0];
	}
}

// Red, green and blue each times the intensity over 256.
static inline u32 cry(u16 pix) {
	u64 const m = cryLanes[pix >> 8] * (pix & 0xff);
	return (u32) (m >> 24 & 0xff0000) | (u32) (m >> 16 & 0xff00) | (u32) (m >> 8 & 0xff);
}

// 16-bit RGB: red in bits 11 to 15, blue in 6 to 10, green in 0 to 5.
static inline u32 rgb16(u16 pix) {
	u32 const r = pix >> 11, b = pix >> 6 & 31, g = pix & 63;
	return (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
}

// ---- Interrupts

// An interrupt applied to the 68000 (a source latched, or the line raised by enabling one waiting)
// raises its bus priority over the blitter's and the graphics processor's normal ones until INT2 is
// written (the manual, INT2). A blit holding it off is below it then: it goes on from here, and waits
// for the rest of the blit when it writes INT2.
static void cpuRaise(void) {
	jag.cpu.raised = 1;
	u64 const at = jag.now > jag.cpu.blitFrom ? jag.now : jag.cpu.blitFrom;
	if (jag.cpu.held && jag.cpu.clock > at) {
		jag.cpu.owed = jag.cpu.clock > jag.cpu.owed ? jag.cpu.clock : jag.cpu.owed;
		jag.cpu.clock = at;
		jag.cpu.held = 0;
	}
}

void tomUpdateIrq(void) {
	u8 const irq = (T.intPending & T.intEnable & 0x1f) != 0;
	if (irq && !jag.cpu.irq) {
		cpuRaise();
	}
	jag.cpu.irq = irq;
}

// A source is latched only while it is enabled: a cartridge's interrupt handler goes round until INT1
// reads no source waiting, and never clears one it didn't enable.
void tomInterrupt(int which) {
	if (!(T.intEnable >> which & 1)) {
		return;
	}
	if (!(T.intPending >> which & 1)) {
		T.intPending |= (u16) (1u << which);
		cpuRaise();
	}
	tomUpdateIrq();
}

// ---- The interrupt timer: the clock divided by PIT0 + 1, and that by PIT1 + 1. PIT0 at zero stops it.

static u64 timerPeriod(void) {
	if (!T.reg[T_PIT0]) {
		return 0;
	}
	u64 const period = (u64) (T.reg[T_PIT0] + 1) * (T.reg[T_PIT1] + 1);
	return period < 16 ? 16 : period;
}

void tomTimer(void) {
	u64 const period = timerPeriod();
	tomInterrupt(INT_TIMER);
	gpuInterrupt(GPU_INT_TIMER);
	jagSchedule(EV_TOM_PIT, period ? jag.event[EV_TOM_PIT] + period : JAG_NEVER);
}

// ---- The object processor

// Eight big-endian bytes.
static inline u64 bigEndian64(const u8* p) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	u64 v;
	memcpy(&v, p, 8);
	return __builtin_bswap64(v);
#else
	return (u64) ((u32) p[0] << 24 | (u32) p[1] << 16 | (u32) p[2] << 8 | p[3]) << 32 | ((u32) p[4] << 24 | (u32) p[5] << 16 | (u32) p[6] << 8 | p[7]);
#endif
}

static inline u64 opPhrase(u32 a) {
	a &= 0xfffff8;
	if (a < 0x800000) {
		return bigEndian64(&jag.ram[a & (JAG_RAM_SIZE - 8)]);  // as ramRead64 reads a phrase
	}
	if (a - 0x800000 + 8 <= jagRomSize) {
		return bigEndian64(&jagRom[a - 0x800000]);
	}
	u64 const high = jagRead32(a, WHO_OP);
	return high << 32 | jagRead32(a + 4, WHO_OP);
}

static inline void opStore(u32 a, u64 v) {
	a &= 0xfffff8;
	if (a < JAG_RAM_SIZE) {
		ramWrite32(a, (u32) (v >> 32));
		ramWrite32(a + 4, (u32) v);
	}
}

static inline u32 clamp(i32 v, i32 high) {
	return (u32) (v < 0 ? 0 : v > high ? high : v);
}

// Read-modify-write: the object's pixel is added to what the line buffer holds, the intensity and the
// two colour fields each as a signed offset that stops at its ends.
static inline u16 opBlend(u16 old, u16 pix) {
	u32 const y = clamp((i32) (old & 0xff) + (i8) pix, 0xff);
	u32 const red = clamp((i32) (old >> 8 & 15) + ((i32) ((u32) pix << 20) >> 28), 15);
	u32 const cyan = clamp((i32) (old >> 12) + ((i32) ((u32) pix << 16) >> 28), 15);
	return (u16) (cyan << 12 | red << 8 | y);
}

// One line of a bitmap object into the line buffer; hscale is how many buffer pixels each of its
// pixels makes, in 32nds. Returns the phrases it fetched.
static u32 opBitmap(u64 p1, u32 data, u32 hscale) {
	i32 x = (i32) (p1 & 0xfff);
	if (x & 0x800) {
		x -= 0x1000;
	}
	u32 const depth = p1 >> 12 & 7, pitch = p1 >> 15 & 7, iwidth = p1 >> 28 & 0x3ff;
	bool const reflect = p1 >> 45 & 1, rmw = p1 >> 46 & 1, trans = p1 >> 47 & 1;
	if (depth > 5) {
		return 0;
	}
	u32 const bpp = 1u << depth, perPhrase = 64 >> depth;
	u64 const mask = bpp == 32 ? 0xffffffffu : (1u << bpp) - 1;
	// The palette's part of the colour table: the index's seven bits are the table address's top
	// seven, those the pixel has room for replaced by the pixel.
	u32 const base = (u32) (p1 >> 38 & 0x7f) << 1 & ~(u32) mask & 0xff;
	// The first pixel shown, counted in the phrase's bits.
	u32 skip = (u32) (p1 >> 49 & 0x3f) >> depth;
	i32 const step = reflect ? -1 : 1, limit = depth == 5 ? JAG_LBUF / 2 : JAG_LBUF;
	u16* const buffer = T.lbuf[T.writing];
	u32 remainder = 0x20, fetched = 0;
	// Unscaled, each pixel is drawn once and the next is a step on; a phrase that lands wholly in the
	// buffer is done without asking of each pixel whether it is in the buffer, and one that is all zeros
	// draws nothing when a zero is transparent or adds nothing (read-modify-write with a colour of 0,
	// which leaves the line buffer as it is).
	if (hscale == 0x20 && depth < 5) {
		bool const zeroNothing = trans || (rmw && (depth == 4 || !T.clut[base]));
		for (u32 i = 0; i < iwidth; i++) {
			if (step > 0 ? x >= limit : x < 0) {
				break;
			}
			u64 const phrase = opPhrase(data);
			data += pitch * 8;
			fetched++;
			u32 const count = perPhrase - skip;
			i32 const last = x + step * (i32) (count - 1);
			u32 shift = 64 - bpp * (skip + 1);
			skip = 0;
			if (zeroNothing && !phrase) {
				x += step * (i32) count;
				continue;
			}
			bool const inside = (x < last ? x : last) >= 0 && (x > last ? x : last) < limit;
			if (depth == 4 && !rmw && inside) {
				// The commonest: 16-bit pixels written as they are.
				for (u32 k = 0; k < count; k++, shift -= 16, x += step) {
					u16 const pix = (u16) (phrase >> shift);
					if (!trans || pix) {
						buffer[x] = pix;
					}
				}
				continue;
			}
			for (u32 k = 0; k < count; k++, shift -= bpp, x += step) {
				u32 const pix = (u32) (phrase >> shift & mask);
				if ((trans && !pix) || (!inside && (x < 0 || x >= limit))) {
					continue;
				}
				u16 const colour = depth < 4 ? T.clut[base | pix] : (u16) pix;
				if (!rmw) {
					buffer[x] = colour;
				} else if (colour) {
					buffer[x] = opBlend(buffer[x], colour);
				}
			}
		}
		return fetched;
	}
	for (u32 i = 0; i < iwidth; i++) {
		// Nothing more can land in the buffer.
		if (step > 0 ? x >= limit : x < 0) {
			break;
		}
		u64 const phrase = opPhrase(data);
		data += pitch * 8;
		fetched++;
		for (u32 k = skip; k < perPhrase; k++) {
			u32 const pix = (u32) (phrase >> (64 - bpp * (k + 1)) & mask);
			for (; remainder >= 0x20; remainder -= 0x20, x += step) {
				if (x < 0 || x >= limit || (trans && !pix)) {
					continue;
				}
				if (depth == 5) {
					buffer[2 * x] = (u16) (pix >> 16);
					buffer[2 * x + 1] = (u16) pix;
				} else {
					u16 const colour = depth < 4 ? T.clut[base | pix] : (u16) pix;
					buffer[x] = rmw ? opBlend(buffer[x], colour) : colour;
				}
			}
			remainder += hscale;
		}
		skip = 0;
	}
	return fetched;
}

// The list from where it was left, until a stop object, a graphics processor object (which waits for
// the flag register to be written) or too many objects for one line. What it fetched holds the 68000
// off the bus.
static inline u32 halfLine(void);

// The object processor goes down its list until a stop object, or until the line is over: a list with
// no end (one that links back on itself, as a cartridge's is before it has made its own) takes the bus
// for the whole line and no longer, and is begun again on the next.
static void opRun(void) {
	u32 const vc = T.opVc;
	u32 const lineTicks = 2 * halfLine() - 8;
	u32 a = T.opAt, ticks = 0;
	for (unsigned count = 0; count < 4096 && ticks < lineTicks; count++) {
		u64 const p0 = opPhrase(a);
		u32 const ypos = p0 >> 3 & 0x7ff, link = (u32) (p0 >> 24 & 0x7ffff) << 3;
		ticks += 3;
		switch (p0 & 7) {
		case 0:    // a bitmap
		case 1: {  // a scaled bitmap
			u32 height = p0 >> 14 & 0x3ff, data = (u32) (p0 >> 43) << 3;
			if (ypos <= vc && height) {
				u64 const p1 = opPhrase(a + 8);
				u32 const dwidth = p1 >> 18 & 0x3ff;
				if ((p0 & 7) == 0) {
					ticks += 3 + 3 * opBitmap(p1, data, 0x20);
					height--;
					data += dwidth * 8;
				} else {
					// The remainder is the display lines this line of data still has to be drawn on:
					// one less after each, and when it has gone under, lines of data are passed over
					// (each the vertical scale's worth) until it hasn't.
					u64 p2 = opPhrase(a + 16);
					u32 const hscale = p2 & 0xff, vscale = p2 >> 8 & 0xff;
					i32 remainder = (i32) (p2 >> 16 & 0xff) - 0x20;
					ticks += 6 + 3 * opBitmap(p1, data, hscale);
					while (remainder < 0 && vscale && height) {
						remainder += (i32) vscale;
						height--;
						data += dwidth * 8;
					}
					p2 = (p2 & ~(0xffull << 16)) | (u64) (remainder & 0xff) << 16;
					opStore(a + 16, p2);
				}
				opStore(a, (p0 & 0x000007ffff003fffull) | (u64) height << 14 | (u64) (data >> 3 & 0x1fffff) << 43);
			}
			a = link;
			break;
		}
		case 2:  // a graphics processor object: its interrupt, and a wait for the flag register
			if (GPU_OBJECT_BY_LINE && ypos != vc && ypos != 0x7ff) {
				a += 8;
				break;
			}
			T.ob = p0;
			T.opAt = a + 8;
			T.opWaiting = 1;
			gpuInterrupt(GPU_INT_OBJECT);
			jagStall(ticks < lineTicks ? ticks : lineTicks);
			return;
		case 3: {  // a branch
			bool take;
			switch (p0 >> 14 & 7) {
			case 0: take = ypos == vc || ypos == 0x7ff; break;
			case 1: take = ypos > vc; break;
			case 2: take = ypos < vc; break;
			case 3: take = T.reg[T_OBF] & 1; break;
			case 4: take = vc & 1; break;
			default: take = false; break;
			}
			a = take ? link : a + 8;
			break;
		}
		case 4:  // a stop object: the 68000 interrupted, if the object's bit 3 asks for it
			T.ob = p0;
			if (p0 & 8) {
				tomInterrupt(INT_OBJECT);
			}
			T.opActive = 0;
			jagStall(ticks < lineTicks ? ticks : lineTicks);
			return;
		default:
			T.opActive = 0;
			jagStall(ticks < lineTicks ? ticks : lineTicks);
			return;
		}
	}
	T.opActive = 0;
	jagStall(ticks < lineTicks ? ticks : lineTicks);
}

// ---- The picture

// A horizontal register's 11 bits as ticks from the start of the line: bit 10 is the second half.
static inline u32 across(u16 v, u32 half) {
	return (v & 0x400 ? half : 0) + (v & 0x3ff);
}

static inline u32 halfLine(void) {
	u32 const hp = (T.reg[T_HP] & 0x3ff) + 1u;
	// Not set up yet: a television's.
	return hp < 256 ? (jag.pal ? 851 : 845) : hp;
}

static inline u32 lastHalfLine(void) {
	u32 const vp = T.reg[T_VP] & 0x7ff;
	return vp < 64 ? (jag.pal ? 623 : 523) : vp;
}

// The field's window: from the end of blanking to its start, across and down.
// A program may change the pixel's width partway down (a wide-pixel picture over a narrow-pixel panel):
// the picture is made of the narrowest pixel the field before used, and each line fills it at its own
// width.
static void geometry(void) {
	u32 const half = halfLine();
	u32 pw = (T.reg[T_VMODE] >> 9 & 7) + 1u;
	if (T.finest && T.finest < pw) {
		pw = T.finest;
	}
	T.finest = 0;
	u32 left = across(T.reg[T_HBE], half), right = across(T.reg[T_HBB], half);
	if (right <= left || right > 2 * half) {
		left = 0;
		right = 2 * half;
	}
	u32 width = (right - left) / pw;
	if (width > JAG_VIDEO_WIDTH) {
		width = JAG_VIDEO_WIDTH;
	}
	u32 top = T.reg[T_VBE] & 0x7fe, bottom = T.reg[T_VBB] & 0x7ff;
	if (bottom > lastHalfLine() + 1) {
		bottom = lastHalfLine() + 1;
	}
	if (bottom <= top) {
		top = 0;
		bottom = lastHalfLine() + 1;
	}
	u32 height = (bottom - top) / 2;
	if (height > JAG_VIDEO_HEIGHT) {
		height = JAG_VIDEO_HEIGHT;
	}
	T.left = (u16) left;
	T.top = (u16) top;
	T.width = (u16) (width ? width : 1);
	T.height = (u16) (height ? height : 1);
	T.pixelWidth = (u16) pw;
	// Where the line buffer is shown: from HDB1 to HDE, in the picture's columns.
	u32 begin = across(T.reg[T_HDB1], half), end = across(T.reg[T_HDE], half);
	if (end <= begin) {
		begin = left;
		end = right;
	}
	displayFrom = begin > left ? (begin - left + pw - 1) / pw : 0;
	displayTo = end > left ? (end - left) / pw : 0;
	if (displayTo > T.width) {
		displayTo = T.width;
	}
	if (displayFrom > displayTo) {
		displayFrom = displayTo;
	}
}

// The line buffer just written, as the picture's row for its line.
static void showLine(void) {
	if (T.opVc < T.top) {
		return;
	}
	u32 const row = (u32) (T.opVc - T.top) >> 1;
	if (row >= T.height || !jagVideo) {
		return;
	}
	u32* out = jagVideo + row * JAG_VIDEO_WIDTH;
	u32 const vmode = T.reg[T_VMODE];
	if (!(vmode & 1)) {
		memset(out, 0, T.width * sizeof(u32));
		return;
	}
	u32 const border = (u32) (T.reg[T_BORD1] & 0xff) << 16 | (u32) (T.reg[T_BORD1] >> 8) << 8 | (T.reg[T_BORD2] & 0xff);
	u32 const from = T.lineActive ? displayFrom : T.width, to = T.lineActive ? displayTo : T.width;
	for (u32 x = 0; x < from && x < T.width; x++) {
		out[x] = border;
	}
	for (u32 x = to; x < T.width; x++) {
		out[x] = border;
	}
	if (!T.lineActive) {
		return;
	}
	const u16* buffer = T.lbuf[T.writing];
	// The pixels the window's left edge cuts off the front of the line buffer.
	u32 const half = halfLine(), begin = across(T.reg[T_HDB1], half);
	// This line's pixels may be wider than the picture's: across counts sixteenths of one of them.
	u32 const mine = (vmode >> 9 & 7) + 1u, step = 16 * T.pixelWidth / mine;
	if (!T.finest || mine < T.finest) {
		T.finest = (u16) mine;
	}
	u32 at = begin < T.left ? 16 * (T.left - begin) / mine : 0;
	at += (from - displayFrom) * step;
	u32 const mode = vmode >> 1 & 3;
	// The place in the buffer only goes up along the line: the pixels before it runs out of the
	// buffer, then the border.
	u32 const limit = (mode == 1 ? JAG_LBUF / 2 : JAG_LBUF) << 4;
	u32 x = from;
	if (mode == 1) {
		// 24-bit: green and red in one word, blue in the next.
		for (; x < to && at < limit; x++, at += step) {
			u32 const index = at >> 4, high = buffer[2 * index], low = buffer[2 * index + 1];
			out[x] = (high & 0xff) << 16 | (high >> 8) << 8 | (low & 0xff);
		}
	} else if (vmode & 0x100) {
		// Variable mode: bit 0 says which each pixel is.
		for (; x < to && at < limit; x++, at += step) {
			u16 const pix = buffer[at >> 4];
			out[x] = pix & 1 ? rgb16(pix & 0xfffe) : cry(pix);
		}
	} else if (mode == 0) {
		// A pixel the same as the one before (most are) is the same colour.
		u32 last = 0x10000, colour = 0;
		for (; x < to && at < limit; x++, at += step) {
			u16 const pix = buffer[at >> 4];
			if (pix != last) {
				last = pix;
				colour = cry(pix);
			}
			out[x] = colour;
		}
	} else {
		for (; x < to && at < limit; x++, at += step) {
			out[x] = rgb16(buffer[at >> 4]);
		}
	}
	for (; x < to; x++) {
		out[x] = border;
	}
}

static void startLine(void) {
	u32 const vmode = T.reg[T_VMODE];
	T.opVc = T.vc;
	T.lineOpen = 1;
	T.opWaiting = 0;
	T.opActive = 0;
	// The display's lines: from VDB to VDE (which programs put past the last line, as Atari told them to).
	T.lineActive = T.vc >= (T.reg[T_VDB] & 0x7ffu) && T.vc < (T.reg[T_VDE] & 0x7ffu);
	if (!T.lineActive) {
		return;
	}
	if (vmode & 0x80) {
		u16* buffer = T.lbuf[T.writing];
		u16 const bg = T.reg[T_BG];
		for (unsigned i = 0; i < JAG_LBUF; i++) {
			buffer[i] = bg;
		}
	}
	if (T.opOff) {
		return;
	}
	T.opAt = T.olp;
	T.opActive = 1;
	opRun();
}

void tomHalfLine(void) {
	u64 const when = jag.event[EV_HALFLINE];
	jagSchedule(EV_HALFLINE, when + halfLine());
	T.lineStart = when;
	u32 const last = lastHalfLine();
	bool wrapped = false;
	if (++T.vc > last) {
		T.vc = 0;
		// An odd count of half lines is an interlaced display: the fields take turns.
		T.field = last & 1 ? 0 : T.field ^ 1;
		wrapped = true;
	}
	if (T.vc == (T.reg[T_VI] & 0x7ff)) {
		tomInterrupt(INT_VIDEO);
	}
	if (T.vc & 1) {
		return;
	}
	if (T.lineOpen) {
		showLine();
		T.writing ^= 1;
	}
	if (wrapped) {
		T.frames++;
		jagVideoWidth = T.width;
		jagVideoHeight = T.height;
		jagVideoPixel = T.pixelWidth;
		jag.frameDone = 1;
		geometry();
	}
	startLine();
}

void tomLoaded(void) {
	geometry();
}

void tomPower(void) {
	geometry();
	jagVideoWidth = T.width;
	jagVideoHeight = T.height;
	jagVideoPixel = T.pixelWidth;
	jagSchedule(EV_HALFLINE, halfLine());
}

// ---- The registers

u16 tomRead16(u32 a, int who) {
	u32 const off = a & 0x7ffe;
	if (off >= 0x2000 && off < 0x4000) {
		return gpuBusRead16(a);
	}
	if (off >= 0x400 && off < 0x800) {
		return T.clut[off >> 1 & 0xff];
	}
	if (off >= 0x800 && off < 0x2000) {
		u32 const index = (off & 0x7ff) >> 1;
		u32 const which = off < 0x1000 ? 0 : off < 0x1800 ? 1 : T.writing;
		return index < JAG_LBUF ? T.lbuf[which][index] : 0;
	}
	if (off >= 0x100) {
		return T.reg[T_MEMCON1];
	}
	switch (off >> 1) {
	case T_MEMCON1:
	case T_MEMCON2:
		return T.reg[off >> 1];
	case T_HC: {
		// Ticks into the half line, and which half in bit 10.
		u64 const now = jagTime(who);
		u32 ticks = now > T.lineStart ? (u32) (now - T.lineStart) : 0;
		u32 const half = halfLine();
		if (ticks >= half) {
			ticks = half - 1;
		}
		return (u16) (ticks | (T.vc & 1) << 10);
	}
	case T_VC: return (u16) (T.vc | T.field << 11);
	case T_LPH:
	case T_LPV:
		return 0;
	case T_OB0:
	case T_OB0 + 1:
	case T_OB0 + 2:
	case T_OB0 + 3:
		// The least significant word is at the lowest address.
		return (u16) (T.ob >> (16 * ((off >> 1) - T_OB0)));
	case T_PIT0:
	case T_PIT1: {
		// The two counters as they stand.
		u64 const next = jag.event[EV_TOM_PIT], now = jagTime(who);
		if (next == JAG_NEVER || next <= now) {
			return 0;
		}
		u64 const left = next - now, pre = T.reg[T_PIT0] + 1u;
		return (u16) (off >> 1 == T_PIT0 ? left % pre : left / pre);
	}
	case T_INT1: return T.intPending & 0x1f;
	default:
		// A register that can't be read: the read bus has the first memory configuration register.
		return T.reg[T_MEMCON1];
	}
}

void tomWrite16(u32 a, u16 v, u16 mask, int who) {
	u32 const off = a & 0x7ffe;
	if (off >= 0x2000 && off < 0x4000) {
		gpuBusWrite16(a, v, mask);
		return;
	}
	if (off >= 0x400 && off < 0x800) {
		u16* entry = &T.clut[off >> 1 & 0xff];
		*entry = (u16) ((*entry & ~mask) | (v & mask));
		return;
	}
	if (off >= 0x800 && off < 0x2000) {
		u32 const index = (off & 0x7ff) >> 1;
		u32 const which = off < 0x1000 ? 0 : off < 0x1800 ? 1 : T.writing;
		if (index < JAG_LBUF) {
			u16* entry = &T.lbuf[which][index];
			*entry = (u16) ((*entry & ~mask) | (v & mask));
		}
		return;
	}
	if (off >= 0x100) {
		return;
	}
	u32 const reg = off >> 1;
	u16 const old = T.reg[reg];
	T.reg[reg] = (u16) ((old & ~mask) | (v & mask));
	switch (reg) {
	case T_VC:
		T.vc = T.reg[reg] & 0x7ff;
		T.field = T.reg[reg] >> 11 & 1;
		break;
	case T_OLP:
	case T_OLP + 1:
		// The list pointer's low word is at the lower address.
		T.olp = ((u32) T.reg[T_OLP + 1] << 16 | T.reg[T_OLP]) & 0xfffff8;
		T.opOff = 0;
		break;
	case T_OBF:
		// The object processor, stopped at a graphics processor object, goes on.
		if (T.opWaiting) {
			T.opWaiting = 0;
			opRun();
		}
		break;
	case T_PIT0:
	case T_PIT1: {
		u64 const period = timerPeriod();
		jagSchedule(EV_TOM_PIT, period ? jagTime(who) + period : JAG_NEVER);
		break;
	}
	case T_INT1:
		// The low byte enables; a bit of the high byte clears what is waiting.
		T.reg[reg] = old;
		if (mask & 0x00ff) {
			T.intEnable = v & 0x1f;
		}
		if (mask & 0xff00) {
			T.intPending &= (u16) ~(v >> 8 & 0x1f);
		}
		tomUpdateIrq();
		break;
	case T_INT2:
		// The end of an interrupt routine: the bus priorities as they were, and a blit the 68000 went
		// on past while above it now holds it off until the blit is over or the next interrupt. While
		// an interrupt is still applied, the 68000 stays above.
		if (jag.cpu.irq) {
			break;
		}
		jag.cpu.raised = 0;
		if (jag.cpu.owed > jag.cpu.clock) {
			jag.cpu.blitFrom = jag.cpu.clock;
			jag.cpu.clock = jag.cpu.owed;
			jag.cpu.held = 1;
		}
		jag.cpu.owed = 0;
		break;
	default:
		break;
	}
}
