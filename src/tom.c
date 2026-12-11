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

#include <stdlib.h>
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

void tomCryColours(u32 out[256]) {
	for (u32 c = 0; c < 256; c++) {
		out[c] = cryRed[c] | (u32) cryGreen[c] << 8 | (u32) cryRed[c ^ 0xf0] << 16;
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
			if (depth < 4 && !rmw && inside) {
				// Through the palette, written as they are.
				u32 const m = (u32) mask;
				if (trans) {
					for (u32 k = 0; k < count; k++, shift -= bpp, x += step) {
						u32 const pix = (u32) (phrase >> shift) & m;
						if (pix) {
							buffer[x] = T.clut[base | pix];
						}
					}
				} else {
					for (u32 k = 0; k < count; k++, shift -= bpp, x += step) {
						buffer[x] = T.clut[base | ((u32) (phrase >> shift) & m)];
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
			if (depth < 5 && !rmw) {
				// Written as it is: its colour found once, and put in each of the buffer's pixels it
				// covers.
				u32 const n = remainder >> 5;
				if (n && !(trans && !pix)) {
					u16 const colour = depth < 4 ? T.clut[base | pix] : (u16) pix;
					for (u32 j = 0; j < n; j++, x += step) {
						if (x >= 0 && x < limit) {
							buffer[x] = colour;
						}
					}
				} else {
					x += step * (i32) n;
				}
				remainder = (remainder & 0x1f) + hscale;
				continue;
			}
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

// ---- The 2x picture (jag.h): each line the object processor draws is drawn again at twice the
// resolution, into two rows of a line buffer twice as wide, one pair for each of the console's two
// line buffers. A line a processor wrote into the console's line buffer is shown as the console's,
// each pixel doubled.
static u16 hiLbuf[2][2][2 * JAG_LBUF];
static bool hiTouched[2];

// Whether each 2x line buffer is, for now, its console line buffer with every pixel doubled (in both
// rows), and so isn't kept: after the background fills it, and while only objects that draw the same
// at 2x as doubled (see opBitmapHi) are drawn on it. hiKeep makes it again from the console's line
// buffer when something is to be drawn that isn't, or a processor is to write the console's buffer.
static bool hiLazy[2];
static bool hiFlat[2];

static void hiKeep(u32 which) {
	if (!hiLazy[which]) {
		return;
	}
	const u16* from = T.lbuf[which];
	u16* row = hiLbuf[which][0];
	for (u32 i = 0; i < JAG_LBUF; i++) {
		row[2 * i] = row[2 * i + 1] = from[i];
	}
	memcpy(hiLbuf[which][1], row, sizeof(hiLbuf[which][1]));
	hiLazy[which] = false;
	hiFlat[which] = true;
}

// ---- The 2x picture's jobs, sampled once the picture is done (jagHiSampling, jag.h)

u8 jagHiSampling;
static u32* hiJobs;
static u32 hiJobCount;
static u32 hiLines[JAG_VIDEO_HEIGHT * JAG_HI_LINE];
static u32 hiLineCount;
static u16* hiMaps;
// Each line buffer's map as it is drawn (JAG_HI_MAP, jag.h), whether it has a job in it, and the first
// job of the line it holds.
static u16 hiMap[2][2][2 * JAG_LBUF];
static bool hiMapUsed[2];
static u32 hiLineJobs[2];
// The colour tables the jobs were drawn with; hiClutWrites counts writes to the table, and hiClutKept
// is the count when the last one was kept.
static u16 hiCluts[JAG_HI_CLUTS * JAG_CLUT];
static u32 hiClutCount, hiClutWrites, hiClutKept;
static struct JagHiFrame hiFrame;
// With JAG_HI_LATER: each line's 2x line buffer (laid out as its map), its border and its width, kept
// to be shown once the jobs are done, whether it has jobs and whether its two rows are the same; and
// the jobs' quarters.
static u16* hiBufs;
static u32 hiLineBorder[JAG_VIDEO_HEIGHT], hiLineWidth[JAG_VIDEO_HEIGHT];
static bool hiLineHasJobs[JAG_VIDEO_HEIGHT], hiLineFlat[JAG_VIDEO_HEIGHT];
static u16* hiResults;

void jagSetHiSampling(u32 how) {
	if (how != JAG_HI_NOW && !hiJobs) {
		hiJobs = malloc((size_t) JAG_HI_JOBS * JAG_HI_JOB * sizeof(u32));
		hiMaps = malloc((size_t) JAG_VIDEO_HEIGHT * JAG_HI_MAP * sizeof(u16));
		if (!hiJobs || !hiMaps) {
			free(hiJobs);
			free(hiMaps);
			hiJobs = NULL;
			hiMaps = NULL;
			how = JAG_HI_NOW;
		}
	}
	if (how == JAG_HI_LATER && !hiBufs) {
		hiBufs = malloc((size_t) JAG_VIDEO_HEIGHT * JAG_HI_MAP * sizeof(u16));
		hiResults = malloc((size_t) JAG_HI_JOBS * 4 * sizeof(u16));
		if (!hiBufs || !hiResults) {
			free(hiBufs);
			free(hiResults);
			hiBufs = NULL;
			hiResults = NULL;
			how = JAG_HI_NOW;
		}
	}
	jagHiSampling = (u8) how;
	tomHiBegin();
}

// Whether jagHiSnapshot has been called this field.
static bool hiSnapped;
void (*jagHiSnapshot)(void);

static void hiSnapshot(void) {
	hiSnapped = true;
	if (jagHiSnapshot) {
		jagHiSnapshot();
	} else if (jagHiSampling == JAG_HI_LATER) {
		jagHiQuarters(0, 1);
		jagHiApply(0, 1);
	}
}

// A field begins: no jobs yet.
void tomHiBegin(void) {
	hiSnapped = false;
	hiJobCount = hiLineCount = hiClutCount = 0;
	for (u32 w = 0; w < 2; w++) {
		hiLineJobs[w] = 0;
		if (hiMapUsed[w]) {
			memset(hiMap[w], 0, sizeof(hiMap[w]));
			hiMapUsed[w] = false;
		}
	}
}

const struct JagHiFrame* jagHiFrame(void) {
	hiFrame = (struct JagHiFrame) { hiJobs, hiJobCount, hiLines, hiLineCount, hiMaps, hiCluts, hiClutCount };
	return &hiFrame;
}

// The colour table as it is now, kept for the jobs: its index in hiCluts.
static u32 hiClut(void) {
	if (!hiClutCount || hiClutKept != hiClutWrites) {
		if (hiClutCount == JAG_HI_CLUTS) {
			return hiClutCount - 1;
		}
		memcpy(&hiCluts[hiClutCount * JAG_CLUT], T.clut, sizeof(T.clut));
		hiClutKept = hiClutWrites;
		hiClutCount++;
	}
	return hiClutCount - 1;
}

// A line buffer's line begins: its map empty, its jobs from here.
static void hiMapBegin(u32 which) {
	if (hiMapUsed[which]) {
		memset(hiMap[which], 0, sizeof(hiMap[which]));
		hiMapUsed[which] = false;
	}
	hiLineJobs[which] = hiJobCount;
}

// The record of the pixel of 8 or 16 bits at a, if it is still the pixel there.
static inline const struct HiRec* hiLive(u32 a, u32 depth) {
	a &= 0xffffff;
	if (a + 2 > JAG_RAM_SIZE) {
		return NULL;
	}
	const struct HiRec* r = &hiRec[a];
	if (!r->tex) {
		return NULL;
	}
	u32 const v = depth == 4 ? (u32) jag.ram[a] << 8 | jag.ram[a + 1] : jag.ram[a];
	return r->tag == v ? r : NULL;
}

// The step from one pixel's place in its source to another's, when both have records and were drawn
// from the same picture.
struct HiStep {
	bool ok;
	i32 u, v;
};

static inline struct HiStep hiStep(const struct HiRec* p, const struct HiRec* n) {
	struct HiStep s = { false, 0, 0 };
	if (p && n && (p->tex == n->tex || blitHiSameSource(p->tex, n->tex))) {
		s.ok = true;
		s.u = (i32) ((u32) n->u - (u32) p->u);
		s.v = (i32) ((u32) n->v - (u32) p->v);
	}
	return s;
}

static inline bool hiAlike(i32 a, i32 b) {
	i32 const tolerance = ((a < 0 ? -a : a) + (b < 0 ? -b : b)) / 4 + 0x4000;
	return a - b <= tolerance && b - a <= tolerance;
}

// Whether the step s from a pixel to its neighbour is one to sample along: the neighbour was drawn
// from the same picture near it, and the step is like the one from the neighbour to the pixel after
// it, or from the pixel before to this one: along a surface the steps change slowly. A step of more
// than 16 texels, or one unlike those beside it, is a jump: a picture that repeats (a tiled floor) is
// drawn in pieces that end where it would wrap round, and two surfaces may meet that share a picture.
static inline bool hiNear(struct HiStep s, struct HiStep after, struct HiStep before) {
	if (!s.ok || s.u > 0x100000 || s.u < -0x100000 || s.v > 0x100000 || s.v < -0x100000) {
		return false;
	}
	return (after.ok && hiAlike(s.u, after.u) && hiAlike(s.v, after.v)) ||
		(before.ok && hiAlike(s.u, before.u) && hiAlike(s.v, before.v));
}

static inline i64 hiLength(i64 u, i64 v) {
	u = u < 0 ? -u : u;
	v = v < 0 ? -v : v;
	return u > v ? u : v;
}

// Whether a step (u, v) one way across the picture is kept, tested against the step the other way:
// to the neighbour ahead that way, or else from the one behind.
static inline bool hiAcross(i32 u, i32 v, struct HiStep ahead, struct HiStep behind) {
	struct HiStep const o = ahead.ok ? ahead : behind;
	if (!o.ok) {
		return true;
	}
	i64 const cross = (i64) u * o.v - (i64) v * o.u, h = hiLength(u, v), w = hiLength(o.u, o.v);
	return (cross < 0 ? -cross : cross) >= h * w / 4 || h <= w;
}

// What hiQuarters looked up for the pixel before, along a line of an object: the records at it and
// the two after it, and the steps between them. The next pixel's left, own and right records are
// among them, so it looks up only its far right one and those above and below.
struct HiWalk {
	bool valid;
	u32 at, right, right2;
	const struct HiRec *p, *r, *r2;
	struct HiStep toRight, toRight2;
};

// A pixel's four quarters at 2x, q[0] and q[1] the upper left and right, q[2] and q[3] the lower,
// for the pixel at a (value, as the console has it), pixel k of the phrase at pa in an object whose
// phrases are pitch phrases apart and whose lines next bytes apart. A pixel a blit drew from a source
// it walked is sampled half way to its neighbour on the right and to the one below (hiNear); any
// other is as it is, and so is the upper left quarter, the console's own pixel. Nothing is sampled
// beyond a pixel's neighbours, where the picture may have wrapped round, nor below the object's last line
// (below is how many of its lines are under this one, up to 2): what is in memory after it is not part
// of its picture, and may be a frame being drawn. Returns whether the pixel had a record. w carries
// lookups from one pixel to the next along the line (start it not valid).
//
// Across a surface and down it the places in a picture move in different directions. Where they move
// the same way, the picture is kept as a strip (a sprite stored a column after another, addressed
// as one long row): of the two steps only the shorter goes to a neighbouring texel, and the longer
// jumps to another column of the strip.
static NOINLINE bool hiQuarters(u32 value, u32 depth, u32 a, u32 pa, u32 k, u32 perPhrase, u32 bytes, u32 pitch, u32 next, u32 below,
	u32 q[4], struct HiWalk* w) {
	q[0] = q[1] = q[2] = q[3] = value;
	u32 const over = pitch * 8;
	u32 const right = k + 1 < perPhrase ? a + bytes : pa + over;
	u32 const right2 = k + 2 < perPhrase ? a + 2 * bytes : pa + over + (k + 2 - perPhrase) * bytes;
	u32 const left = k ? a - bytes : pa - over + 8 - bytes;
	const struct HiRec *p, *r, *l;
	struct HiStep toRight, fromLeft;
	if (w->valid && w->right == a && w->at == left && w->right2 == right) {
		p = w->r;
		r = w->r2;
		l = w->p;
		toRight = w->toRight2;
		fromLeft = w->toRight;
	} else {
		p = hiLive(a, depth);
		if (!p) {
			w->valid = false;
			return false;
		}
		r = hiLive(right, depth);
		l = hiLive(left, depth);
		toRight = hiStep(p, r);
		fromLeft = hiStep(l, p);
	}
	if (!p) {
		w->valid = false;
		return false;
	}
	const struct HiRec* const r2 = hiLive(right2, depth);
	struct HiStep const toRight2 = hiStep(r, r2);
	*w = (struct HiWalk) { true, a, right, right2, p, r, r2, toRight, toRight2 };
	const struct HiRec* const b = below ? hiLive(a + next, depth) : NULL;
	struct HiStep const down1 = hiStep(p, b), down2 = hiStep(b, below > 1 ? hiLive(a + 2 * next, depth) : NULL),
	                    fromAbove = hiStep(hiLive(a - next, depth), p);
	// Each step taken is tested against the other way's, whether or not that one is taken.
	bool const across = hiNear(toRight, toRight2, fromLeft) && hiAcross(toRight.u, toRight.v, down1, fromAbove);
	bool const down = hiNear(down1, down2, fromAbove) && hiAcross(down1.u, down1.v, toRight, fromLeft);
	i32 const hu = toRight.u, hv = toRight.v, wu = down1.u, wv = down1.v;
	if (across || down) {
		blitHiQuarters(p->tex, p->u, p->v, hu, hv, wu, wv, across, down, q);
	}
	return true;
}

// Whether any pixel from a to a + size (in the RAM) has ever had a record since the record began.
static inline bool hiAnyRecord(u32 a, u32 size) {
	a &= 0xffffff;
	if (a >= JAG_RAM_SIZE) {
		return false;
	}
	u32 last = a + size;
	last = last > JAG_RAM_SIZE ? JAG_RAM_SIZE - 1 : last;
	for (u32 page = a >> HI_PAGE_BITS; page <= last >> HI_PAGE_BITS; page++) {
		if (hiPages[page]) {
			return true;
		}
	}
	return false;
}

// hiFlat: whether each of the two 2x line buffers has its two rows the same: so after the background
// fills it, until something draws its rows apart. Then only one row is converted for the picture.

static inline void hiPut(u16* buffer, i32 x, u32 v, u32 depth, bool rmw, u32 base) {
	if (depth == 5) {
		buffer[2 * x] = (u16) (v >> 16);
		buffer[2 * x + 1] = (u16) v;
	} else {
		u16 const colour = depth < 4 ? T.clut[base | v] : (u16) v;
		buffer[x] = rmw ? opBlend(buffer[x], colour) : colour;
	}
}

// One line of a bitmap object drawn again into the 2x line buffer: each of its pixels as two across,
// each half of its line as one of the two rows. Row s draws half sub[s] (0 upper, 1 lower) of the
// object's line of data at data[s], which has below[s] of the object's lines under it (up to 2); next is
// how far apart its lines are. Two rows from the same line of data are drawn together.
static void opBitmapHi(u64 p1, const u32 data[2], const u32 sub[2], const u32 below[2], u32 next, u32 hscale) {
	i32 x0 = (i32) (p1 & 0xfff);
	if (x0 & 0x800) {
		x0 -= 0x1000;
	}
	u32 const depth = p1 >> 12 & 7, pitch = p1 >> 15 & 7, iwidth = p1 >> 28 & 0x3ff;
	bool const reflect = p1 >> 45 & 1, rmw = p1 >> 46 & 1, trans = p1 >> 47 & 1;
	if (depth > 5) {
		return;
	}
	u32 const bpp = 1u << depth, perPhrase = 64 >> depth, bytes = bpp >> 3;
	u64 const mask = bpp == 32 ? 0xffffffffu : (1u << bpp) - 1;
	u32 const base = (u32) (p1 >> 38 & 0x7f) << 1 & ~(u32) mask & 0xff;
	i32 const step = reflect ? -1 : 1, limit = 2 * (depth == 5 ? JAG_LBUF / 2 : JAG_LBUF);
	bool const one = data[0] == data[1];
	u32 const span = iwidth * pitch * 8;
	bool const sampled = (depth == 3 || depth == 4) && (hiAnyRecord(data[0], span) || (!one && hiAnyRecord(data[1], span)));
	// Drawn at 2x, an object of 16 bits or fewer at its own size with no records is its 1x pixels
	// doubled: on a doubled buffer it needn't be drawn again.
	if (hiLazy[T.writing]) {
		if (!sampled && one && hscale == 0x20 && depth <= 4) {
			return;
		}
		hiKeep(T.writing);
	}
	// A phrase of zeros draws nothing, as at 1x (without records, which could make something of it).
	bool const zeroNothing = !sampled && hscale == 0x20 && (trans || (rmw && (depth == 4 || !T.clut[base])));
	bool found = false;
	// Sampled later (jagHiSampling): a recorded pixel's quarters are left to a job, except in an object added to
	// what is under it, or on a line of 24-bit pixels, whose buffer holds other than these pixels.
	u32 const which = T.writing;
	bool const deferred = sampled && jagHiSampling, defer = deferred && !rmw && (T.reg[T_VMODE] >> 1 & 3) != 1;
	u32 const clut = defer && depth == 3 ? hiClut() : 0;
	// Each pixel the console's at its own size, two across on each row: its colour once, then four writes.
	bool const plain = hscale == 0x20 && !rmw && depth <= 4 && (!sampled || deferred);
	for (u32 pass = 0; pass < (one ? 1u : 2u); pass++) {
		u16* const first = hiLbuf[T.writing][pass];
		u16* const second = hiLbuf[T.writing][1];
		u32 const qa = 2 * sub[pass], qb = 2 * sub[1];
		// Mirrored, the first pixel's first half is the right one of the two it becomes.
		i32 x = 2 * x0 + (reflect ? 1 : 0);
		u32 remainder = 0x20, skip = (u32) (p1 >> 49 & 0x3f) >> depth, at = data[pass];
		struct HiWalk walk = { .valid = false };
		for (u32 i = 0; i < iwidth; i++) {
			if (step > 0 ? x >= limit : x < 0) {
				break;
			}
			u64 const phrase = opPhrase(at);
			u32 const pa = at & 0xfffff8;
			if (zeroNothing && !phrase) {
				x += step * 2 * (i32) (perPhrase - skip);
				skip = 0;
				at += pitch * 8;
				continue;
			}
			for (u32 k = skip; k < perPhrase; k++) {
				u32 const pix = (u32) (phrase >> (64 - bpp * (k + 1)) & mask);
				if (plain) {
					u32 const a = pa + k * bytes, local = hiJobCount - hiLineJobs[which];
					u32 code = 0;
					if (defer && hiJobCount < JAG_HI_JOBS && local < JAG_HI_LINE_JOBS - 1 && hiLive(a, depth)) {
						u32* job = &hiJobs[hiJobCount++ * JAG_HI_JOB];
						job[0] = (a & 0xffffff) | (u32) (depth == 4) << 24 | k << 25 | (u32) trans << 28 | below[pass] << 29;
						job[1] = (pa & 0xffffff) | pitch << 24;
						job[2] = next;
						job[3] = pix | base << 16 | clut << 24;
						code = (local + 1) << 2;
						hiMapUsed[which] = true;
						found = true;
					}
					bool const mapped = hiMapUsed[which], drawn = !trans || pix;
					if (drawn || code) {
						u16 const colour = depth < 4 ? T.clut[base | pix] : (u16) pix;
						for (u32 hx = 0; hx < 2; hx++, x += step) {
							if ((u32) x >= (u32) limit) {
								continue;
							}
							if (drawn) {
								first[x] = colour;
								if (one) {
									second[x] = colour;
								}
							}
							if (mapped) {
								hiMap[which][pass][x] = (u16) (code ? code | (qa + hx) : 0);
								if (one) {
									hiMap[which][1][x] = (u16) (code ? code | (qb + hx) : 0);
								}
							}
						}
					} else {
						x += 2 * step;
					}
					continue;
				}
				u32 q[4];
				// The job's code in the map (JAG_HI_MAP, jag.h) without its quarter, 0 for none.
				u32 code = 0;
				if (sampled && !deferred) {
					found |= hiQuarters(pix, depth, pa + k * bytes, pa, k, perPhrase, bytes, pitch, next, below[pass], q, &walk);
				} else {
					q[0] = q[1] = q[2] = q[3] = pix;
					u32 const a = pa + k * bytes, local = hiJobCount - hiLineJobs[which];
					if (defer && hiJobCount < JAG_HI_JOBS && local < JAG_HI_LINE_JOBS - 1 && hiLive(a, depth)) {
						u32* job = &hiJobs[hiJobCount++ * JAG_HI_JOB];
						job[0] = (a & 0xffffff) | (u32) (depth == 4) << 24 | k << 25 | (u32) trans << 28 | below[pass] << 29;
						job[1] = (pa & 0xffffff) | pitch << 24;
						job[2] = next;
						job[3] = pix | base << 16 | clut << 24;
						code = (local + 1) << 2;
						hiMapUsed[which] = true;
						found = true;
					}
				}
				bool const mapped = hiMapUsed[which];
				for (u32 hx = 0; hx < 2; hx++) {
					u32 const v0 = q[qa + hx], v1 = q[qb + hx];
					for (; remainder >= 0x20; remainder -= 0x20, x += step) {
						if (x < 0 || x >= limit) {
							continue;
						}
						// A job's quarter is mapped whether or not the console's pixel is drawn: where it
						// is 0 in a transparent object, the GPU draws the quarter unless it is 0 too.
						if (!trans || v0) {
							hiPut(first, x, v0, depth, rmw, base);
							if (mapped) {
								hiMap[which][pass][x] = (u16) (code ? code | (qa + hx) : 0);
							}
						} else if (code) {
							hiMap[which][pass][x] = (u16) (code | (qa + hx));
						}
						if (one && (!trans || v1)) {
							hiPut(second, x, v1, depth, rmw, base);
							if (mapped) {
								hiMap[which][1][x] = (u16) (code ? code | (qb + hx) : 0);
							}
						} else if (one && code) {
							hiMap[which][1][x] = (u16) (code | (qb + hx));
						}
					}
					remainder += hscale;
				}
			}
			skip = 0;
			at += pitch * 8;
		}
	}
	if (!one || (found && sub[0] != sub[1])) {
		hiFlat[T.writing] = false;
	}
}

// A scaled object's line at 2x. The upper row is the line of data the console draws; the lower one is
// half way to the line it draws next, so an object drawn smaller shows the lines the console passes
// over, and one drawn larger the lower half of its line on the display lines after the first half's.
static void opScaledHi(u64 p1, u64 p2, u32 data, u32 height, u32 next, u32 hscale) {
	u32 const vscale = p2 >> 8 & 0xff, field = p2 >> 16 & 0xff;
	// The lines of data passed over before the next display line, as opRun goes on to it.
	u32 skipped = 0, left = height;
	for (i32 r = (i32) field - 0x20; r < 0 && vscale && left; r += (i32) vscale, left--) {
		skipped++;
	}
	// How far down its line of data this display line starts, and half a display line on, in halves.
	u32 halves[2];
	for (u32 s = 0; s < 2; s++) {
		i32 const pos = (vscale > field ? (i32) (vscale - field) : 0) + 16 * (i32) s;
		u32 const h = vscale ? (u32) (2 * pos) / vscale : s;
		halves[s] = h > 1 ? 1 : h;
	}
	if (skipped) {
		halves[1] = skipped;
	}
	u32 d[2], sub[2], below[2];
	for (u32 s = 0; s < 2; s++) {
		u32 line = halves[s] >> 1;
		sub[s] = halves[s] & 1;
		if (line >= height) {
			line = height - 1;
			sub[s] = 1;
		}
		d[s] = data + line * next;
		below[s] = height - 1 - line < 2 ? height - 1 - line : 2;
	}
	opBitmapHi(p1, d, sub, below, next, hscale);
}

// The list from where it was left, until a stop object, a graphics processor object (which waits for
// the flag register to be written) or too many objects for one line. What it fetched holds the 68000
// off the bus.
static inline u32 halfLine(void);

// The object processor's time on the line: the 68000 is held for it, and the processors below it on the
// bus wait for it (tomBusWait). With the refreshes it does no more than the line: those owed while a
// list with no end has the whole line are done inside that time, as they are above it on the bus.
static void opDone(u32 ticks) {
	u32 const line = 2 * halfLine() - 8;
	u32 const room = T.opBus < line ? line - T.opBus : 0;
	ticks = ticks < room ? ticks : room;
	T.opBus += ticks;
	jagStall(ticks);
}

// The RAM's refresh: one is owed every 64 ticks times one more than MEMCON2's bits 8 to 11 (none at 0),
// up to eight. Those owed are done together when the object processor reaches a stop object, or when
// eight are owed; each takes 8, 7, 6 or 4 ticks by the DRAM speed, above every other master, and leaves
// no row open (the netlist notes).
static u32 refreshes(bool all) {
	u32 const rate = T.reg[T_MEMCON2] >> 8 & 15;
	if (!rate) {
		return 0;
	}
	u32 const period = 64 * (rate + 1);
	if (T.refOwed > 8 * period) {
		T.refOwed = 8 * period;
	}
	u32 const n = T.refOwed / period;
	if (!n || (!all && n < 8)) {
		return 0;
	}
	T.refOwed -= n * period;
	static const u8 each[4] = { 8, 7, 6, 4 };
	jag.dramRow = ~0u;
	return n * each[T.reg[T_MEMCON1] >> 5 & 3];
}

// The object processor goes down its list until a stop object, or until the line is over: a list with
// no end (one that links back on itself) takes the bus for the whole line and no longer, and is begun
// again on the next.
// A phrase of a bitmap's data takes 4 ticks of the bus: two probe programs run on a console, with 8-bit
// bitmaps, have the 68000 lose that much to each (docs/OPEN-QUESTIONS.md, 19 and 56), and it is the
// time the manual gives the object processor to write the phrase's eight pixels to the line buffer.
enum { OP_PHRASE = 4 };
// Its address counter holds bits 3 to 21 (the netlist, OB.NET): a link, or a step to the next phrase,
// changes only those, and the top two bits stay as the list's pointer was written. A list begun in a
// cartridge goes on in the cartridge: one that links to 2000 reads it at 802000, not in RAM.
static void opRun(void) {
	u32 const vc = T.opVc;
	u32 const lineTicks = 2 * halfLine() - 8;
	u32 const top = T.olp & 0xc00000;
	u32 a = T.opAt, ticks = 0;
	for (unsigned count = 0; count < 4096 && ticks < lineTicks; count++) {
		u64 const p0 = opPhrase(a);
		u32 const ypos = p0 >> 3 & 0x7ff, link = top | (u32) (p0 >> 24 & 0x7ffff) << 3;
		u32 const next = top | ((a + 8) & 0x3ffff8);
		ticks += 3;
		switch (p0 & 7) {
		case 0:    // a bitmap
		case 1: {  // a scaled bitmap
			u32 height = p0 >> 14 & 0x3ff, data = (u32) (p0 >> 43) << 3;
			if (ypos <= vc && height) {
				u64 const p1 = opPhrase(a + 8);
				u32 const dwidth = p1 >> 18 & 0x3ff;
				if ((p0 & 7) == 0) {
					// At 2x first: it may need the console's line buffer as it was before the object.
					if (UNLIKELY(jagHiRes)) {
						u32 const d[2] = { data, data }, sub[2] = { 0, 1 }, under = height - 1 < 2 ? height - 1 : 2, below[2] = { under, under };
						opBitmapHi(p1, d, sub, below, dwidth * 8, 0x20);
					}
					ticks += 3 + OP_PHRASE * opBitmap(p1, data, 0x20);
					height--;
					data += dwidth * 8;
				} else {
					// The remainder is the display lines this line of data still has to be drawn on:
					// one less after each, and when it has gone under, lines of data are passed over
					// (each the vertical scale's worth) until it hasn't.
					u64 p2 = opPhrase(a + 16);
					u32 const hscale = p2 & 0xff, vscale = p2 >> 8 & 0xff;
					i32 remainder = (i32) (p2 >> 16 & 0xff) - 0x20;
					if (UNLIKELY(jagHiRes)) {
						opScaledHi(p1, p2, data, height, dwidth * 8, hscale);
					}
					ticks += 6 + OP_PHRASE * opBitmap(p1, data, hscale);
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
				a = next;
				break;
			}
			T.ob = p0;
			T.opAt = next;
			T.opWaiting = 1;
			gpuInterrupt(GPU_INT_OBJECT);
			opDone(ticks < lineTicks ? ticks : lineTicks);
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
			a = take ? link : next;
			break;
		}
		case 4:  // a stop object: the 68000 interrupted, if the object's bit 3 asks for it
			T.ob = p0;
			if (p0 & 8) {
				tomInterrupt(INT_OBJECT);
			}
			T.opActive = 0;
			opDone((ticks < lineTicks ? ticks : lineTicks) + refreshes(true));
			return;
		default:
			T.opActive = 0;
			opDone(ticks < lineTicks ? ticks : lineTicks);
			return;
		}
	}
	T.opActive = 0;
	opDone(ticks < lineTicks ? ticks : lineTicks);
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

// A line buffer's pixels as a row of the picture, from x to `to`: at is the place in the buffer in
// sixteenths of a pixel and step how far it goes for each pixel of the row; the place only goes up
// along the row, and where it reaches limit the buffer has run out. Returns where it ran out.
static inline u32 convertLine(u32* out, const u16* buffer, u32 x, u32 to, u32 at, u32 step, u32 limit, u32 vmode) {
	u32 const mode = vmode >> 1 & 3;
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
	} else if (mode == 0 && !(step & 15) && at < limit) {
		// Each column a whole number of the buffer's pixels on (the line's pixels as wide as the
		// picture's, most often): four at a time, none waiting on the one before.
		u32 const stride = step >> 4, left = (limit - at + step - 1) / step;
		u32 const count = to - x < left ? to - x : left;
		const u16* from = buffer + (at >> 4);
		u32* into = out + x;
		u32 k = 0;
		for (; k + 4 <= count; k += 4, from += 4 * stride, into += 4) {
			u16 const a = from[0], b = from[stride], c = from[2 * stride], d = from[3 * stride];
			into[0] = cry(a);
			into[1] = cry(b);
			into[2] = cry(c);
			into[3] = cry(d);
		}
		for (; k < count; k++, from += stride) {
			*into++ = cry(*from);
		}
		x += count;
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
	return x;
}

// A pixel of a line buffer as a colour, in the colour mode VMODE gives.
static inline u32 colourAt(const u16* buffer, u32 index, u32 vmode) {
	u32 const mode = vmode >> 1 & 3;
	if (mode == 1) {
		u32 const high = buffer[2 * index], low = buffer[2 * index + 1];
		return (high & 0xff) << 16 | (high >> 8) << 8 | (low & 0xff);
	}
	u16 const pix = buffer[index];
	if (vmode & 0x100) {
		return pix & 1 ? rgb16(pix & 0xfffe) : cry(pix);
	}
	return mode == 0 ? cry(pix) : rgb16(pix);
}

// A row of the 2x picture from the 2x line buffer, from x to `to` in the console's columns. Each
// column shows a part of the pixel the console shows there, so the 2x picture lies on the console's
// however its pixels are placed: a column a pixel wide or more, the pixel's two halves; a narrower
// one, the half (or halves) of the pixel it covers. A CRY pixel the same as the one before is the
// same colour. Returns where the buffer ran out.
static u32 convertLineHi(u32* out, const u16* buffer, u32 x, u32 to, u32 at, u32 step, u32 limit, u32 vmode) {
	bool const cryOnly = !(vmode & 0x106);
	u32 last = 0x10000, colour = 0;
	for (; x < to && at < limit; x++, at += step) {
		u32 const index = 2 * (at >> 4), part = at & 15;
		u32 left = index, right = index + 1;
		if (step < 16) {
			left += part >= 8;
			right = index + (part + step / 2 >= 8);
		}
		if (cryOnly) {
			for (u32 h = 0; h < 2; h++) {
				u16 const pix = buffer[h ? right : left];
				if (pix != last) {
					last = pix;
					colour = cry(pix);
				}
				out[2 * x + h] = colour;
			}
		} else {
			out[2 * x] = colourAt(buffer, left, vmode);
			out[2 * x + 1] = colourAt(buffer, right, vmode);
		}
	}
	return x;
}

// The 2x picture's two rows for a row of the console's picture, each of its pixels doubled.
static void hiDouble(u32 row, const u32* out) {
	u32* hi = jagVideoHi + 2 * row * JAG_HI_WIDTH;
	for (u32 x = 0; x < T.width; x++) {
		hi[2 * x] = hi[2 * x + 1] = out[x];
	}
	memcpy(hi + JAG_HI_WIDTH, hi, 2 * T.width * sizeof(u32));
}

// The jobs of the line just shown from the 2x line buffer kept (jagHiSampling), with what is needed to
// find where their quarters were shown; a line shown otherwise drops its jobs. A line without jobs is
// kept only if always. Returns whether it was kept.
static bool hiShown;

static bool hiLineKeep(u32 row, u32 from, u32 to, u32 at, u32 step, u32 limit, u32 vmode, bool always) {
	u32 const which = T.writing;
	bool const jobs = hiJobCount != hiLineJobs[which];
	if ((!jobs && !always) || hiLineCount == JAG_VIDEO_HEIGHT) {
		return false;
	}
	u32* line = &hiLines[hiLineCount * JAG_HI_LINE];
	line[0] = row;
	line[1] = hiLineJobs[which];
	line[2] = from;
	line[3] = to;
	line[4] = at;
	line[5] = step;
	line[6] = limit;
	line[7] = vmode;
	if (jobs) {
		memcpy(&hiMaps[(size_t) hiLineCount * JAG_HI_MAP], hiMap[which], sizeof(hiMap[which]));
	}
	hiLineCount++;
	hiShown = true;
	return true;
}

// The 2x picture's two rows for a line kept with JAG_HI_LATER, from its line buffer, as showLineOf makes
// them: rows the same are made once.
static void hiLineRows(u32* hi, const u16* buffer, u32 width, u32 border, bool flat, u32 from, u32 to, u32 at, u32 step, u32 limit,
	u32 vmode) {
	for (u32 s = 0; s < (flat ? 1u : 2u); s++, hi += JAG_HI_WIDTH) {
		for (u32 h = 0; h < 2 * from && h < 2 * width; h++) {
			hi[h] = border;
		}
		for (u32 h = 2 * to; h < 2 * width; h++) {
			hi[h] = border;
		}
		for (u32 h = 2 * convertLineHi(hi, buffer + s * 2 * JAG_LBUF, from, to, at, step, limit, vmode); h < 2 * to; h++) {
			hi[h] = border;
		}
	}
	if (flat) {
		memcpy(hi, hi - JAG_HI_WIDTH, 2 * width * sizeof(u32));
	}
}

void jagHiQuarters(u32 part, u32 parts) {
	u32 const from = (u32) ((u64) hiJobCount * part / parts), to = (u32) ((u64) hiJobCount * (part + 1) / parts);
	struct HiWalk walk = { .valid = false };
	u32 lastNext = 0, lastWide = 2;
	for (u32 i = from; i < to; i++) {
		const u32* job = &hiJobs[i * JAG_HI_JOB];
		u32 const wide = job[0] >> 24 & 1, next = job[2];
		// What one pixel looked up is used for the next only along the same object's line.
		if (wide != lastWide || next != lastNext) {
			walk.valid = false;
			lastWide = wide;
			lastNext = next;
		}
		u32 const depth = wide ? 4 : 3, bytes = wide ? 2 : 1;
		u32 q[4];
		hiQuarters(job[3] & 0xffff, depth, job[0] & 0xffffff, job[1] & 0xffffff, job[0] >> 25 & 7, 64 >> depth, bytes, job[1] >> 24 & 7, next,
			job[0] >> 29 & 3, q, &walk);
		u16* r = &hiResults[i * 4];
		r[0] = (u16) q[0];
		r[1] = (u16) q[1];
		r[2] = (u16) q[2];
		r[3] = (u16) q[3];
	}
}

void jagHiApply(u32 part, u32 parts) {
	u32 const first = hiLineCount * part / parts, end = hiLineCount * (part + 1) / parts;
	for (u32 n = first; n < end; n++) {
		const u32* line = &hiLines[n * JAG_HI_LINE];
		const u16* map = &hiMaps[(size_t) n * JAG_HI_MAP];
		u16* buffer = &hiBufs[(size_t) n * JAG_HI_MAP];
		for (u32 x = 0; hiLineHasJobs[n] && x < JAG_HI_MAP; x++) {
			u32 const m = map[x];
			if (!m) {
				continue;
			}
			u32 const job = line[1] + (m >> 2) - 1, v = hiResults[job * 4 + (m & 3)];
			const u32* j = &hiJobs[job * JAG_HI_JOB];
			// A transparent object's quarter of 0 shows what is under it.
			if ((j[0] >> 28 & 1) && !v) {
				continue;
			}
			buffer[x] = j[0] >> 24 & 1 ? (u16) v : hiCluts[(j[3] >> 24) * JAG_CLUT + ((j[3] >> 16 & 0xff) | v)];
		}
		hiLineRows(jagVideoHi + 2 * line[0] * JAG_HI_WIDTH, buffer, hiLineWidth[n], hiLineBorder[n], hiLineFlat[n], line[2], line[3], line[4],
			line[5], line[6], line[7]);
	}
}

static void showLineOf(void);

static void showLine(void) {
	hiShown = false;
	showLineOf();
	if (UNLIKELY(jagHiSampling)) {
		if (!hiShown) {
			hiJobCount = hiLineJobs[T.writing];
		}
		if (!hiSnapped && T.opVc >= T.top && (u32) (T.opVc - T.top) >> 1 >= (u32) T.height - 1) {
			hiSnapshot();
		}
	}
}

// The line buffer just written, as the picture's row for its line; and at 2x, the 2x line buffer as
// two rows of the 2x picture, made the same way.
static void showLineOf(void) {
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
		if (UNLIKELY(jagHiRes)) {
			hiDouble(row, out);
		}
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
		if (UNLIKELY(jagHiRes)) {
			hiDouble(row, out);
		}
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
	// The pixels before the place in the buffer runs out of the buffer, then the border.
	u32 const limit = (mode == 1 ? JAG_LBUF / 2 : JAG_LBUF) << 4;
	u32 x = convertLine(out, buffer, from, to, at, step, limit, vmode);
	for (; x < to; x++) {
		out[x] = border;
	}
	if (LIKELY(!jagHiRes)) {
		return;
	}
	// A doubled buffer is shown as the console's line doubled, except in 24-bit colour, where the 2x
	// buffer's pixels are laid out differently.
	if (hiTouched[T.writing] || (hiLazy[T.writing] && mode != 1)) {
		hiDouble(row, out);
		return;
	}
	hiKeep(T.writing);
	// Done later, the line is kept and made when the jobs are done (jagHiApply), on their threads.
	if (UNLIKELY(jagHiSampling == JAG_HI_LATER) && hiLineKeep(row, from, to, at, step, limit, vmode, true)) {
		u32 const n = hiLineCount - 1;
		bool const jobs = hiJobCount != hiLineJobs[T.writing], flat = hiFlat[T.writing] && !jobs;
		memcpy(&hiBufs[(size_t) n * JAG_HI_MAP], hiLbuf[T.writing], flat ? sizeof(hiLbuf[T.writing][0]) : sizeof(hiLbuf[T.writing]));
		hiLineBorder[n] = border;
		hiLineWidth[n] = T.width;
		hiLineHasJobs[n] = jobs;
		hiLineFlat[n] = flat;
		return;
	}
	// Two rows the same are made once.
	u32* hi = jagVideoHi + 2 * row * JAG_HI_WIDTH;
	bool const flat = hiFlat[T.writing];
	for (u32 s = 0; s < (flat ? 1u : 2u); s++, hi += JAG_HI_WIDTH) {
		for (u32 h = 0; h < 2 * from && h < 2 * T.width; h++) {
			hi[h] = border;
		}
		for (u32 h = 2 * to; h < 2 * T.width; h++) {
			hi[h] = border;
		}
		for (u32 h = 2 * convertLineHi(hi, hiLbuf[T.writing][s], from, to, at, step, limit, vmode); h < 2 * to; h++) {
			hi[h] = border;
		}
	}
	if (flat) {
		memcpy(hi, hi - JAG_HI_WIDTH, 2 * T.width * sizeof(u32));
	}
	if (UNLIKELY(jagHiSampling == JAG_HI_GPU)) {
		hiLineKeep(row, from, to, at, step, limit, vmode, false);
	}
}

// Where in a line the horizontal count reaches v (bit 10 the half): HDB1, HDB2, HDE and the like.
static u32 lineTick(u32 v) {
	u32 const half = halfLine(), low = v & 0x3ff;
	return low < half ? low + (v >> 10 & 1) * half : 0;
}

// A line's start ends the one before: the object processor, if it was waiting on the graphics
// processor, is done with it. Its run begins when the horizontal count reaches the display's start
// (HDB1 or HDB2, whichever comes first: the netlist notes start it on either), not at the line's.
static void startLine(void) {
	T.opVc = T.vc;
	T.opBus = 0;
	T.lineOpen = 1;
	T.opWaiting = 0;
	T.opActive = 0;
	T.refOwed += 2 * halfLine();
	T.opStart = T.lineStart;
	u32 const forced = refreshes(false);
	if (forced) {
		T.opBus = forced;
		jagStall(forced);
	}
	// The display's lines: from VDB until VDE (tomHalfLine).
	T.lineActive = T.vLatch;
	if (!T.lineActive) {
		return;
	}
	u32 const a = lineTick(T.reg[T_HDB1]), b = lineTick(T.reg[T_HDB2]);
	u32 const at = a < b ? a : b;
	if (at) {
		jagSchedule(EV_OP_START, T.lineStart + at);
		return;
	}
	tomObjectStart();
}

void tomObjectStart(void) {
	u32 const vmode = T.reg[T_VMODE];
	u64 const due = jag.event[EV_OP_START];
	jagSchedule(EV_OP_START, JAG_NEVER);
	T.opStart = due != JAG_NEVER ? due : T.lineStart;
	hiTouched[T.writing] = false;
	if (UNLIKELY(jagHiSampling)) {
		hiMapBegin(T.writing);
	}
	if (vmode & 0x80) {
		u16* buffer = T.lbuf[T.writing];
		u16 const bg = T.reg[T_BG];
		for (unsigned i = 0; i < JAG_LBUF; i++) {
			buffer[i] = bg;
		}
		if (UNLIKELY(jagHiRes)) {
			hiLazy[T.writing] = true;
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
	// The display's lines are a latch (the netlist, VID.NET): set in half line VDB, cleared in half line
	// VDE, and cleared only while the video is off. With VDE past the last line, as Atari told programs
	// to put it, the display goes on into the next field's lines above VDB.
	if (!(T.reg[T_VMODE] & 1)) {
		T.vLatch = 0;
	} else if (T.vLatch ? T.vc == (T.reg[T_VDE] & 0x7ffu) : T.vc == (T.reg[T_VDB] & 0x7ffu)) {
		T.vLatch ^= 1;
	}
	// The video interrupt: in half line VI, when the horizontal count reaches HDE (the netlist notes).
	if (T.vc == (T.reg[T_VI] & 0x7ff)) {
		u32 const at = T.reg[T_HDE] & 0x3ff;
		if (at && at < halfLine()) {
			jagSchedule(EV_VI, when + at);
		} else {
			tomInterrupt(INT_VIDEO);
		}
	}
	if (T.vc & 1) {
		return;
	}
	if (T.lineOpen) {
		showLine();
		T.writing ^= 1;
	}
	if (wrapped) {
		if (UNLIKELY(jagHiSampling) && !hiSnapped) {
			hiSnapshot();
		}
		T.frames++;
		jagVideoWidth = T.width;
		jagVideoHeight = T.height;
		jagVideoPixel = T.pixelWidth;
		jag.frameDone = 1;
		geometry();
	}
	startLine();
}

void tomVideoInterrupt(void) {
	jagSchedule(EV_VI, JAG_NEVER);
	tomInterrupt(INT_VIDEO);
}

// The object processor is above the RISC processors (at their normal priority) and the blitter on the
// bus, and keeps it for its run down the list (each of its objects' RELEASE bits clear, as programs
// leave them): its time is taken from where its run on each line begins. An access in it waits for its
// end (tomOpWait) and then, to the RAM, opens its own row again (tomBusWait).
u32 tomOpWait(u64 when) {
	u32 const busy = T.opBus;
	if (!busy) {
		return 0;
	}
	u64 const line = 2 * (u64) halfLine();
	u64 const into = when >= T.opStart ? (when - T.opStart) % line : line - 1 - (T.opStart - 1 - when) % line;
	return into < busy ? (u32) (busy - into) : 0;
}

u32 tomBusWait(u64 when) {
	u32 const wait = tomOpWait(when);
	return wait ? wait + jagDramOpen() : 0;
}

// A blit is made longer by the object processor's share of each line it runs through, the line under way
// taken as like those, and by opening its row again after each.
u64 tomBusStretch(u64 ticks) {
	u64 const busy = T.opBus, line = 2 * (u64) halfLine();
	if (!busy || 2 * busy >= line) {
		return ticks;
	}
	u64 const longer = ticks + ticks * busy / (line - busy);
	return longer + longer / line * jagDramOpen();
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
		hiClutWrites++;
		return;
	}
	if (off >= 0x800 && off < 0x2000) {
		u32 const index = (off & 0x7ff) >> 1;
		u32 const which = off < 0x1000 ? 0 : off < 0x1800 ? 1 : T.writing;
		if (index < JAG_LBUF) {
			if (UNLIKELY(jagHiRes)) {
				hiKeep(which);
			}
			u16* entry = &T.lbuf[which][index];
			*entry = (u16) ((*entry & ~mask) | (v & mask));
			hiTouched[which] = true;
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
