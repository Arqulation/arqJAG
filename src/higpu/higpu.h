/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Licensed under the GNU General Public License, version 2 or (at your option) any later version: see LICENSE. */
#ifndef ARQ_JAG_HIGPU_H
#define ARQ_JAG_HIGPU_H

// The picture on the GPU, with Arqulators' gfx (Vulkan, or GL and GLES): the console's picture or the 2x
// picture, as the core drew it, shown in the frontend's target. With compute programs (Vulkan, GL 4.3,
// GLES 3.1) the 2x picture's recorded pixels are sampled here as well (JAG_HI_GPU, jag.h): the core draws
// them as the console's pixels and notes jobs, and the GPU works out their quarters at the end of the
// field and puts them in the picture.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gfx.h"

struct HiGpu;

// On a device, or NULL with the reason in error.
struct HiGpu* hiGpuCreate(GfxDevice* device, char* error, size_t errorSize);
void hiGpuDestroy(struct HiGpu* gpu);
GfxDevice* hiGpuDevice(struct HiGpu* gpu);
// Whether the GPU samples the 2x picture (it has compute programs).
bool hiGpuSamples(const struct HiGpu* gpu);
// The memory the field's jobs read, sent as it is: for the core's jagHiSnapshot with JAG_HI_GPU (else
// it is sent with the picture, at the end of the field).
void hiGpuSnapshot(struct HiGpu* gpu);
// The last field's picture, width by height: the console's (hi false) or the 2x picture, with the jobs'
// quarters put in if the core noted them. Returns NULL if it failed.
GfxTexture* hiGpuPicture(struct HiGpu* gpu, bool hi, int width, int height);
// Draws a picture from hiGpuPicture, width by height, into target, which is as large.
void hiGpuShow(struct HiGpu* gpu, GfxTexture* picture, GfxTexture* target, int width, int height);
// Reads a picture from hiGpuPicture back into out (width * height 0x00RRGGBB words), for tests.
bool hiGpuRead(struct HiGpu* gpu, GfxTexture* picture, int width, int height, uint32_t* out);

#endif
