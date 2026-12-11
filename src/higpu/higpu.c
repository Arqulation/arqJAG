/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */

#include "higpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jag.h"

#include "apply.comp.h"
#include "present.frag.h"
#include "present.vert.h"
#include "quarters.comp.h"

// The most cartridge the GPU keeps a copy of, after the RAM.
enum { ROM_MAX = 8 << 20 };

struct HiGpu {
	GfxDevice* device;
	GfxProgram *quarters, *apply, *present;
	// The record and the sources (quarters.comp, Records), the RAM and the cartridge, each job's
	// quarters, and CRY's colours.
	GfxBuffer *records, *memory, *results, *cry;
	// The picture, as large as the largest asked for.
	GfxTexture* picture;
	int pictureWidth, pictureHeight;
	// The cartridge the GPU has a copy of.
	const u8* rom;
	u32 romSize;
	GfxReadback* readback;
	size_t readSize;
	// Whether the memory the jobs read has been sent this field.
	bool snapped;
};

static GfxBuffer* buffer(GfxDevice* d, size_t size, unsigned usage) {
	return gfxCreateBuffer(d, &(struct GfxBufferInfo) { size, usage, GFX_MEMORY_GPU });
}

struct HiGpu* hiGpuCreate(GfxDevice* d, char* error, size_t errorSize) {
	struct HiGpu* g = calloc(1, sizeof(*g));
	if (!g) {
		snprintf(error, errorSize, "no memory");
		return NULL;
	}
	g->device = d;
	g->present = gfxCreateProgram(d, &(struct GfxProgramInfo) { .vertex = GFX_CODE(present_vert), .fragment = GFX_CODE(present_frag),
		.bindings = { [0] = GFX_BIND_TEXTURE }, .constantBytes = 8, .name = "present" });
	if (!g->present) {
		snprintf(error, errorSize, "%s", gfxError(d));
		hiGpuDestroy(g);
		return NULL;
	}
	// Without compute programs the core samples the 2x picture itself.
	g->quarters = gfxCreateProgram(d, &(struct GfxProgramInfo) { .compute = GFX_CODE(quarters_comp),
		.bindings = { GFX_BIND_STORAGE, GFX_BIND_STORAGE, GFX_BIND_STORAGE, GFX_BIND_STORAGE }, .constantBytes = 16, .name = "quarters" });
	g->apply = g->quarters ? gfxCreateProgram(d, &(struct GfxProgramInfo) { .compute = GFX_CODE(apply_comp),
		.bindings = { GFX_BIND_STORAGE, GFX_BIND_STORAGE, GFX_BIND_UNIFORM, GFX_BIND_STORAGE_TEXTURE }, .constantBytes = 16, .name = "apply" })
	                       : NULL;
	if (g->apply) {
		g->records = buffer(d, (size_t) JAG_RAM_SIZE * 12 + (size_t) JAG_HI_TEXES * JAG_HI_TEX * 4, GFX_BUFFER_STORAGE);
		g->memory = buffer(d, (size_t) JAG_RAM_SIZE + ROM_MAX, GFX_BUFFER_STORAGE);
		g->results = buffer(d, (size_t) JAG_HI_JOBS * 16, GFX_BUFFER_STORAGE);
		g->cry = buffer(d, 256 * 4, GFX_BUFFER_UNIFORM);
	}
	if (g->apply && g->records && g->memory && g->results && g->cry) {
		u32 cry[256];
		tomCryColours(cry);
		gfxUpdateBuffer(d, g->cry, 0, cry, sizeof(cry));
		// Every page of the record is sent the first time.
		memset(hiDirty, 1, sizeof(hiDirty));
	} else {
		if (g->quarters) {
			gfxDestroyProgram(d, g->quarters);
		}
		if (g->apply) {
			gfxDestroyProgram(d, g->apply);
		}
		g->quarters = g->apply = NULL;
	}
	return g;
}

void hiGpuDestroy(struct HiGpu* g) {
	if (!g) {
		return;
	}
	GfxDevice* d = g->device;
	GfxProgram* programs[] = { g->quarters, g->apply, g->present };
	for (size_t i = 0; i < sizeof(programs) / sizeof(programs[0]); i++) {
		if (programs[i]) {
			gfxDestroyProgram(d, programs[i]);
		}
	}
	GfxBuffer* buffers[] = { g->records, g->memory, g->results, g->cry };
	for (size_t i = 0; i < sizeof(buffers) / sizeof(buffers[0]); i++) {
		if (buffers[i]) {
			gfxDestroyBuffer(d, buffers[i]);
		}
	}
	if (g->picture) {
		gfxDestroyTexture(d, g->picture);
	}
	if (g->readback) {
		gfxDestroyReadback(d, g->readback);
	}
	free(g);
}

GfxDevice* hiGpuDevice(struct HiGpu* g) {
	return g->device;
}

bool hiGpuSamples(const struct HiGpu* g) {
	return g && g->apply;
}

// Bytes for a buffer, through the frame's stream and copied on the GPU. Writing a buffer the GPU may
// still be reading makes some GLES drivers (Mali's) copy all of it first, so the large buffers are only
// ever written by copies.
static bool send(struct HiGpu* g, GfxBuffer* to, size_t offset, const void* data, size_t size) {
	GfxRef from;
	void* p = gfxStream(g->device, size, 16, &from);
	if (!p) {
		return false;
	}
	memcpy(p, data, size);
	gfxCopyBuffer(g->device, (GfxRef) { to, offset }, from, size);
	return true;
}

// The pages of the record written since they were last sent, a run of them at a time.
static void sendRecords(struct HiGpu* g) {
	enum { PAGES = JAG_RAM_SIZE >> HI_PAGE_BITS, PAGE = (1 << HI_PAGE_BITS) * 12 };
	for (u32 p = 0; p < PAGES;) {
		if (!hiDirty[p]) {
			p++;
			continue;
		}
		u32 end = p;
		while (end < PAGES && hiDirty[end]) {
			hiDirty[end++] = 0;
		}
		send(g, g->records, (size_t) p * PAGE, (const u8*) hiRec + (size_t) p * PAGE, (size_t) (end - p) * PAGE);
		p = end;
	}
}

// The cartridge, when it isn't the one the GPU has.
static void sendRom(struct HiGpu* g) {
	if (g->rom == jagRom && g->romSize == jagRomSize) {
		return;
	}
	g->rom = jagRom;
	g->romSize = jagRomSize;
	u32 const size = jagRomSize < ROM_MAX ? jagRomSize : ROM_MAX;
	if (jagRom && size >= 4) {
		send(g, g->memory, JAG_RAM_SIZE, jagRom, size & ~3u);
	}
}

// The record, the RAM, the cartridge and the sources. A field without jobs needs none of it; the pages
// of the record written in it stay marked for the next.
void hiGpuSnapshot(struct HiGpu* g) {
	if (!g || !g->apply || g->snapped || !jagHiFrame()->jobCount) {
		return;
	}
	GfxDevice* d = g->device;
	g->snapped = true;
	sendRecords(g);
	sendRom(g);
	send(g, g->memory, 0, jag.ram, JAG_RAM_SIZE);
	u32 const texes = blitHiTexCount();
	if (texes) {
		GfxRef from;
		u32* words = gfxStream(d, (size_t) texes * JAG_HI_TEX * 4, 16, &from);
		if (words) {
			for (u32 i = 0; i < texes; i++) {
				blitHiTexWords(i, &words[i * JAG_HI_TEX]);
			}
			gfxCopyBuffer(d, (GfxRef) { g->records, (size_t) JAG_RAM_SIZE * 12 }, from, (size_t) texes * JAG_HI_TEX * 4);
		}
	}
}

// The jobs' quarters worked out and put in the picture.
static void sample(struct HiGpu* g, const struct JagHiFrame* f) {
	GfxDevice* d = g->device;
	hiGpuSnapshot(g);
	u32 const texes = blitHiTexCount();
	// The field's jobs, lines, maps and colour tables, one after the other.
	u32 const lines = f->jobCount * JAG_HI_JOB, maps = lines + f->lineCount * JAG_HI_LINE;
	u32 const cluts = maps + f->lineCount * (JAG_HI_MAP / 2), words = cluts + f->clutCount * (JAG_CLUT / 2);
	GfxRef frame;
	u32* p = gfxStream(d, (size_t) words * 4, 16, &frame);
	if (!p) {
		return;
	}
	memcpy(p, f->jobs, (size_t) f->jobCount * JAG_HI_JOB * 4);
	memcpy(p + lines, f->lines, (size_t) f->lineCount * JAG_HI_LINE * 4);
	memcpy(p + maps, f->maps, (size_t) f->lineCount * JAG_HI_MAP * 2);
	memcpy(p + cluts, f->cluts, (size_t) f->clutCount * JAG_CLUT * 2);
	u32 span = 0;
	for (u32 i = 0; i < f->lineCount; i++) {
		u32 const from = f->lines[i * JAG_HI_LINE + 2], to = f->lines[i * JAG_HI_LINE + 3];
		span = to > from && to - from > span ? to - from : span;
	}

	u32 const quarterConstants[4] = { f->jobCount, JAG_RAM_SIZE * 3, texes, g->romSize < ROM_MAX ? g->romSize : ROM_MAX };
	gfxUse(d, g->quarters, &(struct GfxState) { 0 });
	gfxConstants(d, quarterConstants, sizeof(quarterConstants));
	gfxBindBuffer(d, 0, frame, (size_t) words * 4);
	gfxBindBuffer(d, 1, (GfxRef) { g->records, 0 }, (size_t) JAG_RAM_SIZE * 12 + (size_t) JAG_HI_TEXES * JAG_HI_TEX * 4);
	gfxBindBuffer(d, 2, (GfxRef) { g->memory, 0 }, (size_t) JAG_RAM_SIZE + ROM_MAX);
	gfxBindBuffer(d, 3, (GfxRef) { g->results, 0 }, (size_t) JAG_HI_JOBS * 16);
	gfxDispatch(d, (int) ((f->jobCount + 63) / 64), 1, 1);

	u32 const applyConstants[4] = { lines, maps, cluts, 0 };
	gfxUse(d, g->apply, &(struct GfxState) { 0 });
	gfxConstants(d, applyConstants, sizeof(applyConstants));
	gfxBindBuffer(d, 0, frame, (size_t) words * 4);
	gfxBindBuffer(d, 1, (GfxRef) { g->results, 0 }, (size_t) JAG_HI_JOBS * 16);
	gfxBindBuffer(d, 2, (GfxRef) { g->cry, 0 }, 256 * 4);
	gfxBindStorageTexture(d, 3, g->picture);
	gfxDispatch(d, (int) ((span + 63) / 64), (int) f->lineCount, 2);
}

GfxTexture* hiGpuPicture(struct HiGpu* g, bool hi, int width, int height) {
	GfxDevice* d = g->device;
	if (width <= 0 || height <= 0 || width > JAG_HI_WIDTH || height > JAG_HI_HEIGHT || (hi && !jagVideoHi) || (!hi && !jagVideo)) {
		return NULL;
	}
	if (!g->picture || g->pictureWidth < width || g->pictureHeight < height) {
		if (g->picture) {
			gfxDestroyTexture(d, g->picture);
		}
		g->pictureWidth = width > g->pictureWidth ? width : g->pictureWidth;
		g->pictureHeight = height > g->pictureHeight ? height : g->pictureHeight;
		g->picture = gfxCreateTexture(d, &(struct GfxTextureInfo) { g->pictureWidth, g->pictureHeight, GFX_FORMAT_R32UI,
			GFX_TEXTURE_SAMPLED | (g->apply ? GFX_TEXTURE_STORAGE : 0), 1 });
		if (!g->picture) {
			g->pictureWidth = g->pictureHeight = 0;
			return NULL;
		}
	}
	gfxUploadTexture(d, g->picture, 0, 0, width, height, hi ? jagVideoHi : jagVideo,
		(size_t) (hi ? JAG_HI_WIDTH : JAG_VIDEO_WIDTH) * sizeof(u32));
	if (hi && g->apply && jagHiSampling == JAG_HI_GPU && hiRec) {
		const struct JagHiFrame* f = jagHiFrame();
		if (f->jobCount && f->lineCount) {
			sample(g, f);
		}
	}
	g->snapped = false;
	return g->picture;
}

void hiGpuShow(struct HiGpu* g, GfxTexture* picture, GfxTexture* target, int width, int height) {
	GfxDevice* d = g->device;
	gfxBeginPass(d, &(struct GfxPass) { .colors = { { target, GFX_DISCARD } } });
	gfxUse(d, g->present, &(struct GfxState) { 0 });
	int const size[2] = { width, height };
	gfxConstants(d, size, sizeof(size));
	gfxBindTexture(d, 0, picture, (struct GfxSampler) { 0 });
	gfxDraw(d, 3, 0);
	gfxEndPass(d);
}

bool hiGpuRead(struct HiGpu* g, GfxTexture* picture, int width, int height, uint32_t* out) {
	GfxDevice* d = g->device;
	size_t const size = (size_t) width * height * 4;
	if (!g->readback || g->readSize < size) {
		if (g->readback) {
			gfxDestroyReadback(d, g->readback);
		}
		g->readback = gfxCreateReadback(d, size);
		g->readSize = g->readback ? size : 0;
		if (!g->readback) {
			return false;
		}
	}
	gfxReadTexture(d, g->readback, picture, 0, 0, width, height);
	const void* words = gfxReadbackWait(d, g->readback);
	if (!words) {
		return false;
	}
	memcpy(out, words, size);
	return true;
}
