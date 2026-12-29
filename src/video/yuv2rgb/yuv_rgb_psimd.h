/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not be
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/

#ifndef yuv_rgb_psimd_h_
#define yuv_rgb_psimd_h_

#ifdef SDL_PSEUDO_SIMD

#include "yuv_rgb_common.h"

/* Planar YUV420 (uv_step 1), NV12 or NV21 (uv_step 2) to one of the 8888
   formats, rgb_format is PSIMD_YUV_*. Converts all rows, but only the columns
   that make whole groups of eight, and returns their number. */
extern uint32_t yuv420_psimd(uint32_t width, uint32_t height,
                             const uint8_t *y, const uint8_t *u, const uint8_t *v, uint32_t y_stride, uint32_t uv_stride, int uv_step,
                             uint8_t *rgb, uint32_t rgb_stride,
                             YCbCrType yuv_type, int rgb_format);

#endif // SDL_PSEUDO_SIMD

#endif // yuv_rgb_psimd_h_
