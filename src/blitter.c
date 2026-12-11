/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// Tom's blitter: two address generators (A1 with fractions and clipping, A2 with a mask), an inner
// loop along a line of pixels and an outer loop of lines, and between them a data path of source,
// destination and pattern data, a logic function, comparators that stop a pixel being written,
// Z buffering and Gouraud shading.
//
// A blit is done whole when the command register is written, a pixel at a time whichever mode the
// generators are in: phrase mode's result is what its pixels come to, with the pointer left at the
// phrase after the last one written and the shading and Z values stepped once a phrase. For the time
// it would have taken the blitter reads as busy and the 68000, which is below it on the bus, is kept
// off; the graphics processor is above it (the manual's order of bus priority) and goes on running,
// and the blitter's interrupt comes when the time is up. Under interrupt the 68000 is above a blit at
// normal priority, and goes on until it writes INT2 (tomUpdateIrq).

#include "jag.h"

#include <string.h>

#define B jag.blit

enum {
	A1_BASE, A1_FLAGS, A1_CLIP, A1_PIXEL, A1_STEP, A1_FSTEP, A1_FPIXEL, A1_INC, A1_FINC, A2_BASE, A2_FLAGS, A2_MASK,
	A2_PIXEL, A2_STEP, B_CMD, B_COUNT, B_SRCD, B_DSTD = 18, B_DSTZ = 20, B_SRCZ1 = 22, B_SRCZ2 = 24, B_PATD = 26, B_IINC = 28,
	B_ZINC, B_STOP, B_I0, B_I1, B_I2, B_I3, B_Z0, B_Z1, B_Z2, B_Z3,
};
enum {
	SRCEN = 1 << 0, SRCENZ = 1 << 1, SRCENX = 1 << 2, DSTEN = 1 << 3, DSTENZ = 1 << 4, DSTWRZ = 1 << 5, CLIP_A1 = 1 << 6,
	UPDA1F = 1 << 8, UPDA1 = 1 << 9, UPDA2 = 1 << 10, DSTA2 = 1 << 11, GOURD = 1 << 12, GOURZ = 1 << 13, TOPBEN = 1 << 14,
	TOPNEN = 1 << 15, PATDSEL = 1 << 16, ADDDSEL = 1 << 17, CMPDST = 1 << 25, BCOMPEN = 1 << 26, DCOMPEN = 1 << 27,
	BKGWREN = 1 << 28, BUSHI = 1 << 29, SRCSHADE = 1 << 30,
};

// An address generator: its window and how its pointer moves.
struct Gen {
	u32 base, width, depth, bpp, stride, zoffs, xadd;
	bool xsub, ysub, masked;
	i32 maskX, maskY;
	i32 x, y;  // the pointer, 16.16
};

static void genSetup(struct Gen* g, u32 base, u32 flags, u32 pixel, u32 fraction) {
	static const u8 strides[4] = { 1, 2, 4, 3 };
	g->base = base & 0xfffff8;
	g->stride = strides[flags & 3];
	g->depth = flags >> 3 & 7;
	if (g->depth > 5) {
		g->depth = 5;
	}
	g->bpp = 1u << g->depth;
	g->zoffs = flags >> 6 & 7;
	// The width is a floating point number: two bits after the point, a four-bit exponent.
	g->width = ((4 | (flags >> 9 & 3)) << (flags >> 11 & 15)) >> 2;
	g->xadd = flags >> 16 & 3;
	g->xsub = flags >> 19 & 1;
	g->ysub = flags >> 20 & 1;
	g->masked = false;
	g->x = (i32) ((pixel & 0xffff) << 16 | (fraction & 0xffff));
	g->y = (i32) ((pixel >> 16) << 16 | fraction >> 16);
}

// The pointer's place in memory: its phrase's address, and the bit of the phrase its pixel starts at.
static inline u32 genAddress(const struct Gen* g, u32* bit) {
	// The manual: X is an unsigned 16 bits (a clear done as one long line goes past 32767), and of Y
	// only 12 bits are used, unsigned, the higher ones ignored. A line "above" the window is so one far
	// below it: a cartridge draws spans at Y of -600 and on, which must not come out below the
	// window's base, where they would run through Tom's registers at the top of memory.
	i32 x = (i32) ((u32) g->x >> 16), y = g->y >> 16;
	if (g->masked) {
		x &= g->maskX;
		y &= g->maskY;
	}
	y &= 0xfff;
	// Neither X nor Y is below zero here, and a pixel is a power of two bits.
	u64 const offset = (u64) ((u32) y * g->width + (u32) x) << g->depth;
	*bit = (u32) offset & 63;
	return (g->base + (u32) (offset >> 6) * 8 * g->stride) & 0xffffff;
}

static inline u32 bus8(u32 a) {
	a &= 0xffffff;
	return a < JAG_RAM_SIZE ? jag.ram[a] : jagRead8(a, WHO_BLIT);
}

static inline u32 bus16(u32 a) {
	u32 const at = a & 0xffffff;
	if (LIKELY(at + 1 < JAG_RAM_SIZE)) {
		return (u32) jag.ram[at] << 8 | jag.ram[at + 1];
	}
	return bus8(a) << 8 | bus8(a + 1);
}

static inline void bus8w(u32 a, u32 v) {
	a &= 0xffffff;
	if (a < JAG_RAM_SIZE) {
		jag.ram[a] = (u8) v;
	} else {
		jagWrite8(a, (u8) v, WHO_BLIT);
	}
}

static inline void bus16w(u32 a, u32 v) {
	u32 const at = a & 0xffffff;
	if (LIKELY(at + 1 < JAG_RAM_SIZE)) {
		jag.ram[at] = (u8) (v >> 8);
		jag.ram[at + 1] = (u8) v;
		return;
	}
	bus8w(a, v >> 8);
	bus8w(a + 1, v);
}

static inline u32 pixelRead(u32 a, u32 bit, u32 depth) {
	a += bit >> 3;
	switch (depth) {
	case 3: return bus8(a);
	case 4: return bus16(a);
	case 5: return bus16(a) << 16 | bus16(a + 2);
	default: {
		u32 const bpp = 1u << depth;
		return bus8(a) >> (8 - bpp - (bit & 7)) & ((1u << bpp) - 1);
	}
	}
}

static inline void pixelWrite(u32 a, u32 bit, u32 depth, u32 v) {
	a += bit >> 3;
	switch (depth) {
	case 3: bus8w(a, v); break;
	case 4: bus16w(a, v); break;
	case 5: bus16w(a, v >> 16); bus16w(a + 2, v); break;
	default: {
		u32 const bpp = 1u << depth, shift = 8 - bpp - (bit & 7), mask = ((1u << bpp) - 1) << shift;
		bus8w(a, (bus8(a) & ~mask) | (v << shift & mask));
		break;
	}
	}
}

static inline u32 saturate(i32 v, i32 high) {
	return (u32) (v < 0 ? 0 : v > high ? high : v);
}

// Source and destination added: the source's intensity and its two colour fields are signed offsets,
// each stopping at its ends.
static inline u32 addPixels(u32 s, u32 d, u32 depth) {
	if (depth == 4) {
		u32 const y = saturate((i32) (d & 0xff) + (i8) s, 0xff);
		u32 const low = saturate((i32) (d >> 8 & 15) + ((i32) (s << 20) >> 28), 15);
		u32 const high = saturate((i32) (d >> 12 & 15) + ((i32) (s << 16) >> 28), 15);
		return high << 12 | low << 8 | y;
	}
	if (depth == 3) {
		return saturate((i32) d + (i8) s, 0xff);
	}
	return s + d;
}

// The intensities and the Z values of the four pixels of a phrase moved on by their increments. An
// intensity is the low byte of its pixel in the pattern data with its fraction in the source data,
// and its increment the low 24 bits of the register, signed; the top byte adds to the colour. What
// the intensity carries goes into the colour only where the two carry enables say; otherwise it
// saturates, as Z does (the manual: "clipped there, rather than wrapping round").
static void stepLanes(u32 cmd) {
	if (cmd & GOURD) {
		u32 const inc = B.reg[B_IINC], add = inc & 0xffffff;
		bool const down = inc >> 23 & 1;
		u64 pat = 0, frac = 0;
		for (int lane = 0; lane < 4; lane++) {
			u32 const pix = (u32) (B.patd >> (16 * lane)) & 0xffff;
			u32 low = ((pix & 0xff) << 16 | ((u32) (B.srcd >> (16 * lane)) & 0xffff)) + add;
			u32 const carry = low >> 24;
			if (!(cmd & TOPBEN) && carry != down) {
				low = down ? 0 : 0xffffff;
			}
			u32 const mid = (pix >> 8 & 15) + (inc >> 24 & 15) + (cmd & TOPBEN ? carry : 0);
			u32 const top = (pix >> 12) + (inc >> 28) + (cmd & TOPNEN ? mid >> 4 : 0);
			pat |= (u64) ((top & 15) << 12 | (mid & 15) << 8 | (low >> 16 & 0xff)) << (16 * lane);
			frac |= (u64) (low & 0xffff) << (16 * lane);
		}
		B.patd = pat;
		B.srcd = frac;
	}
	if (cmd & GOURZ) {
		u64 whole = 0, frac = 0;
		for (int lane = 0; lane < 4; lane++) {
			i64 z = (i64) ((((u32) (B.srcz1 >> (16 * lane)) & 0xffff) << 16 | ((u32) (B.srcz2 >> (16 * lane)) & 0xffff))) + (i32) B.reg[B_ZINC];
			z = z < 0 ? 0 : z > 0xffffffff ? 0xffffffff : z;
			whole |= (u64) ((u64) z >> 16) << (16 * lane);
			frac |= (u64) ((u64) z & 0xffff) << (16 * lane);
		}
		B.srcz1 = whole;
		B.srcz2 = frac;
	}
}

// The Z lanes moved on by n steps at once: each stops at the end it goes towards, so n steps are the
// increment n times over, stopped there, as stepLanes would leave them.
static void stepZ(u32 n) {
	i64 const add = (i64) (i32) B.reg[B_ZINC] * n;
	u64 whole = 0, frac = 0;
	for (int lane = 0; lane < 4; lane++) {
		i64 z = (i64) ((((u32) (B.srcz1 >> (16 * lane)) & 0xffff) << 16 | ((u32) (B.srcz2 >> (16 * lane)) & 0xffff))) + add;
		z = z < 0 ? 0 : z > 0xffffffff ? 0xffffffff : z;
		whole |= (u64) ((u64) z >> 16) << (16 * lane);
		frac |= (u64) ((u64) z & 0xffff) << (16 * lane);
	}
	B.srcz1 = whole;
	B.srcz2 = frac;
}

// A generator that goes along a row a pixel at a time, of whole bytes: each pixel the next in its
// phrase, and after a phrase's last the first of the next (stride phrases on).
static inline bool genAlong(const struct Gen* g) {
	return !g->masked && g->depth >= 3 && (g->xadd == 0 || (g->xadd == 1 && !g->xsub));
}

// Where the n pixels from a generator's pointer on start (the phrase's address, *bit the bit in it), if
// they are all in the RAM; or -1. Its X must not wrap within them, and its Y doesn't move.
static inline i32 genRow(const struct Gen* g, u32 n, u32* bit) {
	if (((u32) g->x >> 16) + n > 0x10000) {
		return -1;
	}
	u32 const first = genAddress(g, bit), phrases = (*bit + n * g->bpp + 63) >> 6;
	return first + phrases * 8 * g->stride <= JAG_RAM_SIZE ? (i32) first : -1;
}

static inline u32 ramPixel(const u8* p, u32 bytes) {
	switch (bytes) {
	case 1: return p[0];
	case 2: return (u32) p[0] << 8 | p[1];
	default: return (u32) p[0] << 24 | (u32) p[1] << 16 | (u32) p[2] << 8 | p[3];
	}
}

static inline void ramPixelWrite(u8* p, u32 bytes, u32 v) {
	switch (bytes) {
	case 1: p[0] = (u8) v; break;
	case 2: p[0] = (u8) (v >> 8); p[1] = (u8) v; break;
	default: p[0] = (u8) (v >> 24); p[1] = (u8) (v >> 16); p[2] = (u8) (v >> 8); p[3] = (u8) v; break;
	}
}

// ---- The 2x picture's record (struct HiRec in jag.h)

// A source a blit walked, as the record keeps it: A1's window, and what the blit did with a texel
// before writing it (the comparisons that leave a pixel unwritten, and the shading added to it).
struct HiTex {
	u32 base, flags, pat;
	bool bcomp, dcomp, shaded;
	i8 shade;
	u32 width, bpp, phrase;  // the window's width, its pixels' bits and how far apart its phrases are, from flags
};
enum { HI_TEXES = JAG_HI_TEXES };
static struct HiTex hiTexes[HI_TEXES];
static u16 hiSlots[HI_TEXES];  // a hash of each source: its index in hiTexes + 1
static u32 hiTexCount;

void blitHiForget(void) {
	memset(hiSlots, 0, sizeof(hiSlots));
	hiTexCount = 0;
}

static u32 hiTexOf(const struct HiTex* t) {
	u32 const h = (t->base >> 3) * 2654435761u ^ t->flags * 40503u ^ t->pat * 31u ^ (u32) t->bcomp << 1 ^ (u32) t->dcomp << 2 ^
		(u32) t->shaded << 3 ^ (u32) (u8) t->shade << 4;
	for (;;) {
		for (u32 i = 0; i < HI_TEXES; i++) {
			u32 const slot = (h + i) & (HI_TEXES - 1);
			if (!hiSlots[slot]) {
				// Kept three quarters full at most: then the record starts again.
				if (hiTexCount >= HI_TEXES * 3 / 4) {
					break;
				}
				struct Gen g;
				genSetup(&g, t->base, t->flags, 0, 0);
				hiTexes[hiTexCount] = *t;
				hiTexes[hiTexCount].width = g.width;
				hiTexes[hiTexCount].bpp = g.bpp;
				hiTexes[hiTexCount].phrase = 8 * g.stride;
				hiSlots[slot] = (u16) ++hiTexCount;
				return hiTexCount;
			}
			const struct HiTex* o = &hiTexes[hiSlots[slot] - 1];
			if (o->base == t->base && o->flags == t->flags && o->pat == t->pat && o->bcomp == t->bcomp && o->dcomp == t->dcomp &&
				o->shaded == t->shaded && o->shade == t->shade) {
				return hiSlots[slot];
			}
		}
		hiClear();
	}
}

// A texel read without touching anything but memory: the RAM or the cartridge.
static bool hiRead(u32 a, u32 bytes, u32* v) {
	a &= 0xffffff;
	const u8* p;
	if (a + bytes <= JAG_RAM_SIZE) {
		p = &jag.ram[a];
	} else if (a >= 0x800000 && a - 0x800000 + bytes <= jagRomSize) {
		p = &jagRom[a - 0x800000];
	} else {
		return false;
	}
	*v = bytes == 1 ? p[0] : (u32) p[0] << 8 | p[1];
	return true;
}

u32 blitHiTexCount(void) {
	return hiTexCount;
}

void blitHiTexWords(u32 i, u32 w[JAG_HI_TEX]) {
	const struct HiTex* t = &hiTexes[i];
	w[0] = t->base;
	w[1] = t->flags;
	w[2] = t->pat;
	w[3] = (u32) t->bcomp | (u32) t->dcomp << 1 | (u32) t->shaded << 2 | (u32) (u8) t->shade << 8;
	w[4] = t->width;
	w[5] = t->bpp;
	w[6] = t->phrase;
	w[7] = 0;
}

bool blitHiSameSource(u32 a, u32 b) {
	if (a == b) {
		return true;
	}
	if (!a || !b || a > hiTexCount || b > hiTexCount) {
		return false;
	}
	return hiTexes[a - 1].base == hiTexes[b - 1].base && hiTexes[a - 1].flags == hiTexes[b - 1].flags;
}

// A texel of source t at (u, v), as the blit would have written it; fallback if it would have left
// the pixel unwritten or can't be read.
static inline u32 hiTexel(const struct HiTex* t, i32 u, i32 v, u32 fallback) {
	// As genAddress finds it.
	u32 const x = (u32) u >> 16, y = (u32) (v >> 16) & 0xfff;
	u64 const offset = ((u64) y * t->width + x) * t->bpp;
	u32 const a = (u32) (t->base + (offset >> 6) * t->phrase + ((u32) offset & 63) / 8);
	u32 const bytes = t->bpp >> 3, mask = (1u << t->bpp) - 1;
	u32 s;
	if (!hiRead(a, bytes, &s)) {
		return fallback;
	}
	if ((t->bcomp && !(s & 1)) || (t->dcomp && s == (t->pat & mask))) {
		return fallback;
	}
	if (t->shaded) {
		s = (s & ~0xffu) | saturate((i32) (s & 0xff) + t->shade, 0xff);
	}
	return s & mask;
}

void blitHiQuarters(u32 tex, i32 u, i32 v, i32 hu, i32 hv, i32 wu, i32 wv, bool across, bool down, u32 q[4]) {
	if (!tex || tex > hiTexCount) {
		return;
	}
	const struct HiTex* t = &hiTexes[tex - 1];
	u32 const value = q[0];
	if (across) {
		q[1] = hiTexel(t, u + hu / 2, v + hv / 2, value);
	}
	if (down) {
		q[2] = hiTexel(t, u + wu / 2, v + wv / 2, value);
	}
	q[3] = across && down ? hiTexel(t, u + hu / 2 + wu / 2, v + hv / 2 + wv / 2, value) : across ? q[1] : q[2];
}

// A pixel the blitter wrote: recorded if it is a texel of a source A1 walked (tex), forgotten if not.
static inline void hiNote(u32 a, u32 depth, u32 w, u32 tex, const struct Gen* a1) {
	a &= 0xffffff;
	if ((depth != 3 && depth != 4) || a >= JAG_RAM_SIZE) {
		return;
	}
	struct HiRec* r = &hiRec[a];
	if (r->tex | tex) {
		hiDirty[a >> HI_PAGE_BITS] = 1;
	}
	r->tex = (u16) tex;
	if (tex) {
		hiPages[a >> HI_PAGE_BITS] = 1;
		r->tag = (u16) w;
		r->u = a1->x;
		r->v = a1->y;
	}
}

// The n pixels of a row a plain blit wrote, from where the row starts: a copy's take their source's
// record with them (where the copy puts the rows as they were, each keeps its neighbours), a fill's
// are forgotten.
static void hiRow(bool copy, u32 dp, u32 dbit, u32 sp, u32 sbit, u32 n, u32 bpp, u32 dskip, u32 sskip) {
	for (u32 k = 0; k < n; k++) {
		struct HiRec* const d = &hiRec[dp + (dbit >> 3)];
		hiDirty[(dp + (dbit >> 3)) >> HI_PAGE_BITS] = 1;
		if (copy) {
			*d = hiRec[sp + (sbit >> 3)];
			if (d->tex) {
				hiPages[(dp + (dbit >> 3)) >> HI_PAGE_BITS] = 1;
			}
			sbit += bpp;
			if (sbit == 64) {
				sbit = 0;
				sp += sskip;
			}
		} else {
			d->tex = 0;
		}
		dbit += bpp;
		if (dbit == 64) {
			dbit = 0;
			dp += dskip;
		}
	}
}

enum { PLAIN_ROW = 16 };

// A pixel read outside the RAM, out of the loops that are rarely there.
static NOINLINE u32 busPixel(u32 a, u32 depth) {
	return pixelRead(a, 0, depth);
}

// The blitter's accesses of the RAM, for their time: row is the row open, opened counts the rows it
// opens (docs/OPEN-QUESTIONS.md, 7). Addresses outside the RAM leave its row open.
static inline ALWAYS_INLINE void rowTo(u32 a, u32* row, u32* opened) {
	if ((a & 0xffffff) < 0x800000) {
		u32 const r = jagDramRow(a);
		*opened += r != *row;
		*row = r;
	}
}

// An access by one of a blit's streams (source, destination read or write, either Z): a step in phrase
// mode reads or writes a phrase once for all its pixels, so only a pixel in another phrase than the
// stream's last is an access of its own.
static inline ALWAYS_INLINE void stepTo(bool phrase, u32 a, u32* last, u32* row, u32* opened) {
	u32 const at = a & ~7u;
	if (!phrase || at != *last) {
		*last = at;
		rowTo(at, row, opened);
	}
}

// A line of n pixels sampled from A1 as its increment moves it (a rotated or scaled source), written
// to the RAM from at on, step bytes apart: the full loop's work for such a line, in the same order (a
// source pixel read, compared, clipped, shaded and written), with what the command doesn't do there
// left out and the depth fixed. A1 is left where the line took it.
static inline ALWAYS_INLINE void spanRow(u32 const cmd, u32 const bytes, struct Gen* a1, u32 at, i32 step, u32 n, i32 incX, i32 incY,
	i32 clipW, i32 clipH, i32 shade, u32 pat, u32 dmask, u32* row, u32* opened) {
	u32 const depth = bytes == 1 ? 3 : bytes == 2 ? 4 : 5;
	u32 const base = a1->base, width = a1->width;
	i32 x = a1->x, y = a1->y;
	for (u32 k = 0; k < n; k++, at += (u32) step, x += incX, y += incY) {
		// Where genAddress puts the pixel, its stride one phrase.
		u32 const from = (base + ((((u32) (y >> 16)) & 0xfff) * width + ((u32) x >> 16)) * bytes) & 0xffffff;
		u32 s = from < JAG_RAM_SIZE ? ramPixel(&jag.ram[from], bytes) : busPixel(from, depth);
		rowTo(from, row, opened);
		bool inhibit = false;
		if (cmd & DCOMPEN) {
			inhibit = s == pat;
		}
		if (cmd & CLIP_A1) {
			i32 const cx = x >> 16, cy = y >> 16;
			inhibit |= cx < 0 || cx >= clipW || cy < 0 || cy >= clipH;
		}
		if (!inhibit) {
			if (cmd & SRCSHADE) {
				s = (s & ~0xffu) | saturate((i32) (s & 0xff) + shade, 0xff);
			}
			rowTo(at, row, opened);
			ramPixelWrite(&jag.ram[at], bytes, s & dmask);
		}
	}
	a1->x = x;
	a1->y = y;
}

// A blit with command cmd (see blit).
static inline ALWAYS_INLINE void blitAs(int who, u32 const cmd) {
	struct Gen a1, a2;
	genSetup(&a1, B.reg[A1_BASE], B.reg[A1_FLAGS], B.reg[A1_PIXEL], B.reg[A1_FPIXEL]);
	genSetup(&a2, B.reg[A2_BASE], B.reg[A2_FLAGS], B.reg[A2_PIXEL], 0);
	a2.masked = B.reg[A2_FLAGS] >> 15 & 1;
	a2.maskX = (i32) (B.reg[A2_MASK] & 0xffff);
	a2.maskY = (i32) (B.reg[A2_MASK] >> 16);
	struct Gen* const dst = cmd & DSTA2 ? &a2 : &a1;
	struct Gen* const src = cmd & DSTA2 ? &a1 : &a2;
	// A1's increment, for its add-the-increment mode; A2 has none. Its Y moves a line with each pixel
	// only as A1's control says, for both generators.
	i32 const incX = (i32) ((B.reg[A1_INC] & 0xffff) << 16 | (B.reg[A1_FINC] & 0xffff));
	i32 const incY = (i32) ((B.reg[A1_INC] >> 16) << 16 | B.reg[A1_FINC] >> 16);
	bool const yadd = B.reg[A1_FLAGS] >> 18 & 1;
	i32 const clipW = (i32) (B.reg[A1_CLIP] & 0x7fff), clipH = (i32) (B.reg[A1_CLIP] >> 16 & 0x7fff);
	bool const phrase = dst->xadd == 0;
	u32 const perPhrase = 64 >> dst->depth, dmask = dst->depth == 5 ? 0xffffffffu : (1u << dst->bpp) - 1;
	u32 const smask = src->depth == 5 ? 0xffffffffu : (1u << src->bpp) - 1;
	u32 const zmode = dst->depth == 4 ? cmd >> 18 & 7 : 0, lfu = cmd >> 21 & 15;
	i32 const shade = (i8) (B.reg[B_IINC] >> 16);
	// Z stepped where nothing in the blit reads it (no Z comparison or write) is stepped once at the
	// end, by all its steps together (stepZ).
	bool const laterZ = (cmd & GOURZ) && !zmode && !(cmd & DSTWRZ);
	u32 const laneCmd = laterZ ? cmd & ~(u32) GOURZ : cmd;
	u32 zSteps = 0;
	u32 const inner = B.reg[B_COUNT] & 0xffff;
	u32 outer = B.reg[B_COUNT] >> 16;
	if (!outer) {
		outer = 0x10000;
	}
	// What a step of the inner loop costs: two ticks (a memory cycle on a page of the RAM already open)
	// for its write and for each of its reads.
	// A step's cycles: the write, each read, and (the manual) a tick to turn the bus round from reading
	// to writing.
	u32 const reads = !!(cmd & SRCEN) + !!(cmd & DSTEN) + !!(cmd & SRCENZ) + !!(cmd & DSTENZ);
	u32 const cycle = 2 + 2 * (reads + !!(cmd & DSTWRZ)) + (reads != 0);
	// The 2x picture: a pixel copied as it is (or shaded) from a source A1 walks is recorded with where
	// A1 stood, and any other pixel the blitter writes is forgotten.
	bool const hi = UNLIKELY(hiRec != NULL) && (dst->depth == 3 || dst->depth == 4);
	// The plain blits, most of what programs do: a fill with the pattern data or the source data, and
	// a copy of the source, with nothing read that isn't used, nothing that stops a pixel being written
	// and no line steps inside a line; the source may be shaded (a copy only without the 2x picture,
	// which records a shaded copy's pixels as the loop below does). A fill with the source data, or a
	// shaded blit, is done so only in rows of PLAIN_ROW pixels or more: programs draw lines with short
	// ones, which the loop below does sooner than this can be set up. When the pixels of a line are a row
	// in the RAM for both generators they are done in a loop that does only that: the same pixels
	// written in the same order, the shading stepped and the time counted where the loop below would,
	// the pointers left where it would leave them.
	bool const fill = (cmd & PATDSEL) && !(cmd & SRCEN);
	bool const fillSource = !(cmd & (PATDSEL | ADDDSEL | SRCEN)) && lfu == 12;
	bool const copy = !(cmd & (PATDSEL | ADDDSEL)) && lfu == 12 && (cmd & SRCEN) && src->depth == dst->depth && genAlong(src);
	bool const shaded = (cmd & SRCSHADE) && (fillSource || (copy && !hi));
	u32 const tests = BCOMPEN | DCOMPEN | CLIP_A1 | DSTEN | SRCENZ | DSTENZ | DSTWRZ | (shaded ? 0 : SRCSHADE);
	bool const plain = (fill || fillSource || copy) && !(cmd & tests) && !zmode && !yadd && genAlong(dst);
	u32 const plainFrom = fillSource || shaded ? PLAIN_ROW : 1;
	u32 const bytes = dst->bpp >> 3;
	// The sampled lines: a copy into A2 of pixels A1's increment picks (rotated or scaled), compared
	// with the pattern, clipped or shaded or none, with nothing else read and nothing written but the
	// pixel; A2 a row of the RAM, or a column of it where Y moves a line with each pixel. Without the 2x
	// picture, which records each such pixel (hiNote). Lines whose pixels all fit in the RAM are done by
	// spanRow.
	bool const spanCmd = (cmd & SRCEN) && (cmd & DSTA2) && lfu == 12
		&& !(cmd & (PATDSEL | ADDDSEL | DSTEN | SRCENZ | DSTENZ | DSTWRZ | BCOMPEN | BKGWREN | CMPDST | GOURD));
	bool const span = spanCmd && !hi && !zmode && a1.xadd == 3 && a1.stride == 1 && a2.stride == 1 && !a2.masked
		&& a1.depth == a2.depth && a2.depth >= 3 && ((a2.xadd == 1 && !a2.xsub && !yadd) || (a2.xadd == 2 && yadd));
	u32 hiTex = 0;
	if (hi && src == &a1 && (cmd & SRCEN) && !(cmd & (PATDSEL | ADDDSEL)) && lfu == 12 && a1.depth == dst->depth) {
		struct HiTex const t = { a1.base, B.reg[A1_FLAGS] & 0x7e3f, (u32) B.patd & dmask, !!(cmd & BCOMPEN),
			(cmd & (DCOMPEN | CMPDST)) == DCOMPEN, !!(cmd & SRCSHADE), (i8) shade, 0, 0, 0 };
		hiTex = hiTexOf(&t);
	}
	u64 ticks = 0, budget = 1u << 24;
	u32 row = jag.dramRow, opened = 0, lastS = ~0u, lastD = ~0u, lastW = ~0u, lastSZ = ~0u, lastDZ = ~0u, lastWZ = ~0u;
	for (; outer && budget; outer--) {
		// A count of zero is one step of the loop: a pixel, or what is left of a phrase.
		u32 count = inner;
		if (!count) {
			count = phrase ? perPhrase - ((u32) (dst->x >> 16) & (perPhrase - 1)) : 1;
		}
		ticks += 4;
		if (plain && count >= plainFrom) {
			u32 const n = count < budget ? count : (u32) budget;
			u32 dbit, sbit = 0;
			i32 const to = genRow(dst, n, &dbit), from = copy ? genRow(src, n, &sbit) : 0;
			if (to >= 0 && from >= 0) {
				u32 dp = (u32) to, sp = (u32) from;
				u32 const dbit0 = dbit, sbit0 = sbit;
				u32 const x = (u32) dst->x >> 16, dskip = 8 * dst->stride, sskip = 8 * src->stride;
				// Where the pixels are bytes one after another (one phrase after the next) and the
				// pixel written doesn't change along the row (a fill not shaded line by line by the
				// intensity, or a copy not shaded, of pixels that don't run into the source before it
				// is read), the row is written whole and the steps counted for it.
				u32 const len = n * bytes, at = (u32) to + (dbit >> 3), sat = (u32) from + (sbit >> 3);
				bool const rowFill = !copy && !(laneCmd & GOURD) && dst->stride == 1;
				bool const rowCopy = copy && !shaded && dst->stride == 1 && src->stride == 1 && (at <= sat || sat + len <= at);
				if (rowFill || rowCopy) {
					if (rowFill) {
						// The phrase as it is written from the row's first pixel on.
						u64 const p = fill ? B.patd : B.srcd;
						u64 r = 0;
						for (u32 i = 0; i < perPhrase; i++) {
							u32 const dx = (x + i) & (perPhrase - 1);
							u32 v = (u32) (p >> (phrase ? 64 - dst->bpp * (dx + 1) : 0)) & dmask;
							if (shaded) {
								v = ((v & ~0xffu) | saturate((i32) (v & 0xff) + shade, 0xff)) & dmask;
							}
							r |= (u64) v << (64 - dst->bpp * (i + 1));
						}
						u8 row[8];
						for (u32 i = 0; i < 8; i++) {
							row[i] = (u8) (r >> (56 - 8 * i));
						}
						u8* const into = &jag.ram[at];
						u32 j = 0;
						for (; j + 8 <= len; j += 8) {
							memcpy(into + j, row, 8);
						}
						for (; j < len; j++) {
							into[j] = row[j & 7];
						}
					} else {
						memmove(&jag.ram[at], &jag.ram[sat], len);
					}
					// A step at each phrase's last pixel and at the line's last.
					u32 const ends = phrase ? ((x & (perPhrase - 1)) + n) / perPhrase + (n == count && ((x + n) & (perPhrase - 1)) != 0) : n;
					// The rows: a fill opens each it comes to; a copy goes from its source's row to its
					// destination's at each step, which opens both every time when they are rows apart.
					u32 const d0 = jagDramRow(at), d1 = jagDramRow(at + len - 1);
					if (rowFill) {
						opened += (d1 >= d0 ? d1 - d0 : 0) + (d0 != row);
						row = d1;
					} else {
						u32 const s0 = jagDramRow(sat), s1 = jagDramRow(sat + len - 1);
						if (s1 < d0 || d1 < s0) {
							opened += 2 * ends - (s0 == row);
							row = d1;
						} else {
							u32 const unit = phrase ? 8 : bytes;
							for (u32 e = 0; e < ends; e++) {
								rowTo(sat + e * unit, &row, &opened);
								rowTo(at + e * unit, &row, &opened);
							}
						}
					}
					if (laneCmd & GOURD) {
						for (u32 e = 0; e < ends; e++) {
							stepLanes(laneCmd);
						}
					}
					zSteps += laterZ * ends;
					ticks += (u64) cycle * ends;
				} else for (u32 k = 0; k < n; k++) {
					u32 const dx = (x + k) & (perPhrase - 1);
					u32 v;
					if (copy) {
						stepTo(phrase, sp + (sbit >> 3), &lastS, &row, &opened);
						v = ramPixel(&jag.ram[sp + (sbit >> 3)], bytes);
						sbit += dst->bpp;
						if (sbit == 64) {
							sbit = 0;
							sp += sskip;
						}
					} else {
						v = (u32) ((fill ? B.patd : B.srcd) >> (phrase ? 64 - dst->bpp * (dx + 1) : 0)) & dmask;
					}
					if (shaded) {
						v = ((v & ~0xffu) | saturate((i32) (v & 0xff) + shade, 0xff)) & dmask;
					}
					stepTo(phrase, dp + (dbit >> 3), &lastW, &row, &opened);
					ramPixelWrite(&jag.ram[dp + (dbit >> 3)], bytes, v);
					dbit += dst->bpp;
					if (dbit == 64) {
						dbit = 0;
						dp += dskip;
					}
					if (!phrase || dx == perPhrase - 1 || count - k == 1) {
						stepLanes(laneCmd);
						zSteps += laterZ;
						ticks += cycle;
					}
				}
				// Both pointers moved on n times; neither generator's Y moves (no line steps here).
				if (a1.xadd == 3) {
					a1.x = (i32) ((u32) a1.x + n * (u32) incX);
					a1.y = (i32) ((u32) a1.y + n * (u32) incY);
				} else if (a1.xadd != 2) {
					a1.x = (i32) ((u32) a1.x + n * (a1.xsub && a1.xadd == 1 ? 0xffff0000u : 0x10000u));
				}
				if (a2.xadd < 2) {
					a2.x = (i32) ((u32) a2.x + n * (a2.xsub && a2.xadd == 1 ? 0xffff0000u : 0x10000u));
				}
				if (hi) {
					hiRow(copy, (u32) to, dbit0, (u32) from, sbit0, n, dst->bpp, dskip, sskip);
				}
				count -= n;
				budget -= n;
			}
		}
		if (span && count) {
			u32 const n = count < budget ? count : (u32) budget;
			// A2's pixels: along its row, or down (or up) its column.
			bool const down = a2.xadd == 2;
			i32 const y0 = a2.y >> 16, yn = down ? (a2.ysub ? y0 - (i32) (n - 1) : y0 + (i32) (n - 1)) : y0;
			u32 const x0 = (u32) a2.x >> 16;
			u64 const first = a2.base + (u64) (((u32) y0 & 0xfff) * a2.width + x0) * bytes;
			u64 const last = down ? a2.base + (u64) (((u32) yn & 0xfff) * a2.width + x0) * bytes : first + (u64) (n - 1) * bytes;
			i32 const step = down ? (a2.ysub ? -1 : 1) * (i32) (a2.width * bytes) : (i32) bytes;
			bool const fits = down ? y0 >= 0 && yn >= 0 && y0 <= 0xfff && yn <= 0xfff : x0 + n <= 0x10000;
			if (fits && (first > last ? first : last) + bytes <= JAG_RAM_SIZE) {
				u32 const pat0 = (u32) B.patd & dmask;
				switch (bytes) {
				case 1: spanRow(cmd, 1, &a1, (u32) first, step, n, incX, incY, clipW, clipH, shade, pat0, dmask, &row, &opened); break;
				case 2: spanRow(cmd, 2, &a1, (u32) first, step, n, incX, incY, clipW, clipH, shade, pat0, dmask, &row, &opened); break;
				default: spanRow(cmd, 4, &a1, (u32) first, step, n, incX, incY, clipW, clipH, shade, pat0, dmask, &row, &opened); break;
				}
				// A2 moved on n times; A1's Y isn't moved by the line steps when it adds its increment.
				if (down) {
					a2.y = (i32) ((u32) a2.y + n * (a2.ysub ? 0xffff0000u : 0x10000u));
				} else {
					a2.x = (i32) ((u32) a2.x + n * 0x10000u);
				}
				// Not a phrase at a time (A2 adds one or nothing): a step with each pixel.
				zSteps += laterZ * n;
				ticks += (u64) cycle * n;
				count -= n;
				budget -= n;
			}
		}
		for (; count && budget; count--, budget--) {
			u32 dbit, sbit = 0, saddr = 0;
			u32 const daddr = genAddress(dst, &dbit);
			u32 const dx = (u32) (dst->x >> 16) & (perPhrase - 1);
			// Where this pixel's data is in the 64-bit registers: its place in the phrase, or the
			// bottom of the register for a generator going a pixel at a time.
			u32 const shift = phrase ? 64 - dst->bpp * (dx + 1) : 0, lane = phrase ? 3 - (dx & 3) : 0;
			u32 s, d;
			if (cmd & SRCEN) {
				saddr = genAddress(src, &sbit);
				stepTo(phrase, saddr, &lastS, &row, &opened);
				s = pixelRead(saddr, sbit, src->depth);
			} else {
				s = (u32) (B.srcd >> shift) & dmask;
			}
			if (cmd & DSTEN) {
				stepTo(phrase, daddr, &lastD, &row, &opened);
			}
			d = cmd & DSTEN ? pixelRead(daddr, dbit, dst->depth) : (u32) (B.dstd >> shift) & dmask;
			u32 const pat = (u32) (B.patd >> shift) & dmask;
			u32 sz = 0, dz = 0;
			if (dst->depth == 4) {
				sz = (cmd & (SRCEN | SRCENZ)) == (SRCEN | SRCENZ) ? bus16(saddr + src->zoffs * 8 + (sbit >> 3)) : (u32) (B.srcz1 >> (16 * lane)) & 0xffff;
				dz = cmd & DSTENZ ? bus16(daddr + dst->zoffs * 8 + (dbit >> 3)) : (u32) (B.dstz >> (16 * lane)) & 0xffff;
				if ((cmd & (SRCEN | SRCENZ)) == (SRCEN | SRCENZ)) {
					stepTo(phrase, saddr + src->zoffs * 8, &lastSZ, &row, &opened);
				}
				if (cmd & DSTENZ) {
					stepTo(phrase, daddr + dst->zoffs * 8, &lastDZ, &row, &opened);
				}
			}
			// What stops the pixel being written.
			bool inhibit = false;
			if (cmd & BCOMPEN) {
				inhibit = !(s & 1);
			}
			if (cmd & DCOMPEN) {
				inhibit |= cmd & CMPDST ? d == pat : s == (pat & smask);
			}
			if (zmode) {
				inhibit |= (zmode & 1 && sz < dz) || (zmode & 2 && sz == dz) || (zmode & 4 && sz > dz);
			}
			if (cmd & CLIP_A1) {
				i32 const x = a1.x >> 16, y = a1.y >> 16;
				inhibit |= x < 0 || x >= clipW || y < 0 || y >= clipH;
			}
			if (!inhibit) {
				u32 w;
				if (cmd & SRCSHADE) {
					s = (s & ~0xffu) | saturate((i32) (s & 0xff) + shade, 0xff);
				}
				if (cmd & PATDSEL) {
					w = pat;
				} else if (cmd & ADDDSEL) {
					w = addPixels(s, d, dst->depth);
				} else {
					w = (lfu & 1 ? ~s & ~d : 0) | (lfu & 2 ? ~s & d : 0) | (lfu & 4 ? s & ~d : 0) | (lfu & 8 ? s & d : 0);
				}
				stepTo(phrase, daddr, &lastW, &row, &opened);
				pixelWrite(daddr, dbit, dst->depth, w & dmask);
				if (hi) {
					hiNote(daddr + (dbit >> 3), dst->depth, w & dmask, hiTex, &a1);
				}
				if (cmd & DSTWRZ && dst->depth == 4) {
					stepTo(phrase, daddr + dst->zoffs * 8, &lastWZ, &row, &opened);
					bus16w(daddr + dst->zoffs * 8 + (dbit >> 3), sz);
				}
			} else if (cmd & BKGWREN) {
				stepTo(phrase, daddr, &lastW, &row, &opened);
				pixelWrite(daddr, dbit, dst->depth, d);
				if (cmd & DSTWRZ && dst->depth == 4) {
					stepTo(phrase, daddr + dst->zoffs * 8, &lastWZ, &row, &opened);
					bus16w(daddr + dst->zoffs * 8 + (dbit >> 3), dz);
				}
			}
			// The pointers move on.
			if (a1.xadd == 3) {
				a1.x += incX;
				a1.y += incY;
			} else if (a1.xadd != 2) {
				a1.x += a1.xsub && a1.xadd == 1 ? -0x10000 : 0x10000;
			}
			if (a2.xadd < 2) {
				a2.x += a2.xsub && a2.xadd == 1 ? -0x10000 : 0x10000;
			}
			if (yadd) {
				if (a1.xadd != 3) {
					a1.y += a1.ysub ? -0x10000 : 0x10000;
				}
				a2.y += a2.ysub ? -0x10000 : 0x10000;
			}
			if (!phrase || dx == perPhrase - 1 || count == 1) {
				stepLanes(laneCmd);
				zSteps += laterZ;
				ticks += cycle;
			}
		}
		// A generator going a phrase at a time is left at the start of the next phrase.
		if (a1.xadd == 0) {
			u32 const per = 64 >> a1.depth;
			a1.x = (i32) (((u32) a1.x + ((per - 1) << 16)) & ~((per << 16) - 1));
		}
		if (a2.xadd == 0) {
			u32 const per = 64 >> a2.depth;
			a2.x = (i32) (((u32) a2.x + ((per - 1) << 16)) & ~((per << 16) - 1));
		}
		// Between lines the steps are added.
		if (cmd & UPDA1F) {
			a1.x += (i32) (B.reg[A1_FSTEP] & 0xffff);
			a1.y += (i32) (B.reg[A1_FSTEP] >> 16);
		}
		if (cmd & UPDA1) {
			a1.x += (i32) ((B.reg[A1_STEP] & 0xffff) << 16);
			a1.y += (i32) ((B.reg[A1_STEP] >> 16) << 16);
		}
		if (cmd & UPDA2) {
			a2.x += (i32) ((B.reg[A2_STEP] & 0xffff) << 16);
			a2.y += (i32) ((B.reg[A2_STEP] >> 16) << 16);
		}
	}
	if (zSteps) {
		stepZ(zSteps);
	}
	// The pointers are left where the blit took them.
	B.reg[A1_PIXEL] = ((u32) a1.y & 0xffff0000) | (u32) a1.x >> 16;
	B.reg[A1_FPIXEL] = ((u32) a1.y & 0xffff) << 16 | ((u32) a1.x & 0xffff);
	B.reg[A2_PIXEL] = ((u32) a2.y & 0xffff0000) | (u32) a2.x >> 16;
	// Opening rows of the RAM, and the bus the object processor takes.
	jag.dramRow = row;
	ticks = tomBusStretch(ticks + (u64) opened * jagDramOpen());
	if (ticks > 0x400000) {
		ticks = 0x400000;
	}
	// Busy from where its starter's clock stands, or from the end of a blit not yet over.
	u64 const start = jagTime(who);
	B.busyFrom = B.busyUntil > start ? B.busyUntil : start;
	B.busyUntil = B.busyFrom + ticks;
	if (jag.cpu.raised && !(cmd & BUSHI)) {
		jag.cpu.owed = B.busyUntil > jag.cpu.owed ? B.busyUntil : jag.cpu.owed;
	} else {
		if (!jag.cpu.held) {
			jag.cpu.blitFrom = jag.cpu.clock;
		}
		jagStall((u32) ticks);
		jag.cpu.held = 1;
		// At its high priority a blit is above the 68000 under interrupt too.
		if (cmd & BUSHI) {
			jag.cpu.blitFrom = jag.cpu.clock;
		}
	}
	jagSchedule(EV_BLIT, B.busyUntil);
}

// A blit. The commands programs use most for blits that go through the full loop have copies of it of
// their own, with what they don't do left out: the same blit, compiled for that command.
static void blit(int who) {
	u32 const cmd = B.reg[B_CMD];
	u32 const outside = UPDA1F | UPDA1 | UPDA2 | DSTA2 | BUSHI, rest = cmd & outside;
	switch (cmd & ~outside) {
	case SRCSHADE | 12 << 21 | GOURZ | SRCEN: blitAs(who, rest | SRCSHADE | 12 << 21 | GOURZ | SRCEN); break;
	case SRCSHADE | 12 << 21 | GOURZ | CLIP_A1 | SRCEN: blitAs(who, rest | SRCSHADE | 12 << 21 | GOURZ | CLIP_A1 | SRCEN); break;
	case DCOMPEN | 12 << 21 | CLIP_A1 | SRCEN: blitAs(who, rest | DCOMPEN | 12 << 21 | CLIP_A1 | SRCEN); break;
	case 12 << 21 | SRCEN: blitAs(who, rest | 12 << 21 | SRCEN); break;
	case 12 << 21: blitAs(who, rest | 12 << 21); break;
	case 12 << 21 | 4 << 18 | GOURZ | DSTWRZ | DSTENZ | DSTEN | SRCEN:
		blitAs(who, rest | 12 << 21 | 4 << 18 | GOURZ | DSTWRZ | DSTENZ | DSTEN | SRCEN);
		break;
	case PATDSEL | GOURD: blitAs(who, rest | PATDSEL | GOURD); break;
	case PATDSEL: blitAs(who, rest | PATDSEL); break;
	default: blitAs(who, cmd); break;
	}
}

// A RISC processor's read or write of the RAM: it waits out the object processor's part of the line, and
// opens its row unless that is the one open. Under a blit at normal priority (below both RISC processors
// on the bus) it goes in between two of the blit's cycles: it waits for the one under way and opens its
// own row, and the blit is longer by the access's cycle and by opening its row again. Only an access in
// the blit's own time: the processors take turns, so one behind the others may make accesses from
// before the blit began, which held nothing up; and a blit whose end has been seen to is left over.
u32 jagRamTurn(u64 when, u32 a) {
	u32 const wait = tomBusWait(when), open = jagDramOpen();
	if (when >= B.busyFrom && when < B.busyUntil && jag.event[EV_BLIT] == B.busyUntil && !(B.reg[B_CMD] & BUSHI)) {
		B.busyUntil += 2 + 2 * open;
		jagSchedule(EV_BLIT, B.busyUntil);
		return wait + 1 + open;
	}
	u32 const row = jagDramRow(a);
	if (wait) {
		jag.dramRow = row;
		return wait;
	}
	if (row != jag.dramRow) {
		jag.dramRow = row;
		return open;
	}
	return 0;
}

void blitEvent(void) {
	gpuInterrupt(GPU_INT_BLITTER);
}

u32 blitRead32(u32 a, int who) {
	switch ((a - 0xf02200) >> 2) {
	// The pointers are read where the flags and the mask are written (one of Tom's listed faults), and
	// here at their own addresses too.
	case A1_FLAGS:
	case A1_PIXEL:
		return B.reg[A1_PIXEL];
	case A1_FPIXEL: return B.reg[A1_FPIXEL];
	case A2_MASK:
	case A2_PIXEL:
		return B.reg[A2_PIXEL];
	case B_CMD: return jagTime(who) >= B.busyUntil;  // bit 0: idle
	default: return 0;
	}
}

// An intensity or a Z value of one of a phrase's four pixels: its whole part and its fraction go to
// that pixel's place in two of the data registers. Intensity 0 and Z0 (the lowest addresses) are the
// low sixteen bits, the phrase's last pixel and the one a blit a pixel at a time uses (open question
// 54): programs that shade a phrase at a time give the first pixel's value at Intensity 3.
static inline void setLane(u64* whole, u64 wholeMask, u64* fraction, u32 lane, u32 v) {
	*whole = (*whole & ~(wholeMask << (16 * lane))) | (u64) (v >> 16 & wholeMask) << (16 * lane);
	*fraction = (*fraction & ~(0xffffull << (16 * lane))) | (u64) (v & 0xffff) << (16 * lane);
}

void blitWrite32(u32 a, u32 v, int who) {
	u32 const reg = (a - 0xf02200) >> 2;
	if (reg >= sizeof(B.reg) / sizeof(B.reg[0])) {
		return;
	}
	B.reg[reg] = v;
	if (reg >= B_SRCD && reg < B_IINC) {
		// The data registers: the low long is at the lower address, as Tom's other 64-bit registers have
		// their least significant part first (the high long is what goes first into memory).
		u64* const data[] = { &B.srcd, &B.dstd, &B.dstz, &B.srcz1, &B.srcz2, &B.patd };
		u64* const p = data[(reg - B_SRCD) >> 1];
		*p = reg & 1 ? (*p & 0xffffffffull) | (u64) v << 32 : (*p & 0xffffffff00000000ull) | v;
	} else if (reg >= B_I0 && reg <= B_I3) {
		setLane(&B.patd, 0xff, &B.srcd, reg - B_I0, v);
	} else if (reg >= B_Z0 && reg <= B_Z3) {
		setLane(&B.srcz1, 0xffff, &B.srcz2, reg - B_Z0, v);
	} else if (reg == B_CMD) {
		blit(who);
	}
}
