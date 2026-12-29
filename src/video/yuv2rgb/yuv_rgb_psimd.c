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
#include "SDL_internal.h"

#if defined(SDL_HAVE_YUV) && defined(SDL_PSEUDO_SIMD)

#include "yuv_rgb_internal.h"
#include "yuv_rgb_psimd.h"
#include "../../SDL_psimd_c.h"
#include "../SDL_psimd_rows.h"

uint32_t yuv420_psimd(uint32_t width, uint32_t height,
                      const uint8_t *y, const uint8_t *u, const uint8_t *v, uint32_t y_stride, uint32_t uv_stride, int uv_step,
                      uint8_t *rgb, uint32_t rgb_stride,
                      YCbCrType yuv_type, int rgb_format)
{
    const YUV2RGBParam *const param = &YUV2RGB[yuv_type];
    const psimd_rows_yuv factors = { param->y_shift, param->y_factor, param->v_r_factor, param->u_g_factor, param->v_g_factor, param->u_b_factor };
    const int n = (int)(width & ~7u);
    uint32_t row;

    for (row = 0; row < height; row += 2) {
        SDL_PSIMD_CONSTANTS(k);
        Uint32 *dst0 = (Uint32 *)rgb;
        Uint32 *dst1 = NULL;
        const uint8_t *y1 = NULL;

        if (row + 1 < height) {
            dst1 = (Uint32 *)(rgb + rgb_stride);
            y1 = y + y_stride;
        }

        // A loop of its own for every format
        switch (rgb_format) {
        case PSIMD_YUV_ARGB:
            psimd_rows_yuv420(k, dst0, dst1, y, y1, u, v, uv_step, n, &factors, PSIMD_YUV_ARGB);
            break;
        case PSIMD_YUV_ABGR:
            psimd_rows_yuv420(k, dst0, dst1, y, y1, u, v, uv_step, n, &factors, PSIMD_YUV_ABGR);
            break;
        case PSIMD_YUV_RGBA:
            psimd_rows_yuv420(k, dst0, dst1, y, y1, u, v, uv_step, n, &factors, PSIMD_YUV_RGBA);
            break;
        default:
            psimd_rows_yuv420(k, dst0, dst1, y, y1, u, v, uv_step, n, &factors, PSIMD_YUV_BGRA);
            break;
        }

        y += 2 * y_stride;
        u += uv_stride;
        v += uv_stride;
        rgb += 2 * rgb_stride;
    }
    return (uint32_t)n;
}

#endif // SDL_HAVE_YUV && SDL_PSEUDO_SIMD
