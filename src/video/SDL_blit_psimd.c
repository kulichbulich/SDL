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

#ifdef SDL_PSEUDO_SIMD

/* Blits between the 8888 formats, and 8 bits with a color key, for 64-bit
   processors without SIMD instructions. SDL_psimd_rows.h has the loops. */

#include "SDL_surface_c.h"
#include "SDL_pixels_c.h"
#include "../SDL_psimd_c.h"
#include "SDL_psimd_rows.h"

// Where a byte goes that is `shift` bits up in the source pixel
static Uint32 MoveByte(Uint32 shift, int order)
{
    switch (order) {
    case PSIMD_ORDER_SWAP20:
        return (shift & 8) ? shift : (shift ^ 16);
    case PSIMD_ORDER_SWAP31:
        return (shift & 8) ? (shift ^ 16) : shift;
    case PSIMD_ORDER_LEFT:
        return (shift + 8) & 31;
    case PSIMD_ORDER_RIGHT:
        return (shift + 24) & 31;
    case PSIMD_ORDER_REVERSE:
        return 24 - shift;
    default:
        return shift;
    }
}

static int FindOrder(const SDL_PixelFormatDetails *srcfmt, const SDL_PixelFormatDetails *dstfmt)
{
    int order;
    for (order = 0; order < PSIMD_ORDER_COUNT; ++order) {
        if (MoveByte(srcfmt->Rshift, order) == dstfmt->Rshift &&
            MoveByte(srcfmt->Gshift, order) == dstfmt->Gshift &&
            MoveByte(srcfmt->Bshift, order) == dstfmt->Bshift) {
            break;
        }
    }
    return order;
}

// The mask of the alpha, or of the byte that is not used, for two pixels
static psimd_t AlphaMask(const SDL_PixelFormatDetails *fmt)
{
    Uint32 mask, shift;
    SDL_Get8888AlphaMaskAndShift(fmt, &mask, &shift);
    return PSIMD_TWO((psimd_t)mask);
}

// One loop for every order, because the order is a constant inside it
#define FOR_THIS_ORDER(order, ROWS)                               \
    switch (order) {                                              \
    case PSIMD_ORDER_SAME:    ROWS(PSIMD_ORDER_SAME);    break;   \
    case PSIMD_ORDER_SWAP20:  ROWS(PSIMD_ORDER_SWAP20);  break;   \
    case PSIMD_ORDER_SWAP31:  ROWS(PSIMD_ORDER_SWAP31);  break;   \
    case PSIMD_ORDER_LEFT:    ROWS(PSIMD_ORDER_LEFT);    break;   \
    case PSIMD_ORDER_RIGHT:   ROWS(PSIMD_ORDER_RIGHT);   break;   \
    case PSIMD_ORDER_REVERSE: ROWS(PSIMD_ORDER_REVERSE); break;   \
    }

static void Blit8888to8888PSIMD(SDL_BlitInfo *info)
{
    SDL_PSIMD_CONSTANTS(k);
    const int width = info->dst_w;
    int height = info->dst_h;
    const Uint8 *src = info->src;
    Uint8 *dst = info->dst;
    const psimd_t fill = (info->src_fmt->Amask && info->dst_fmt->Amask) ? 0 : AlphaMask(info->dst_fmt);

#define ROWS(order)                                                                                 \
    for (; height > 0; --height, src += info->src_pitch, dst += info->dst_pitch) {                  \
        psimd_rows_copy(k, (psimd_u32 *)dst, (const psimd_u32 *)src, width, order, fill);           \
    }
    FOR_THIS_ORDER(FindOrder(info->src_fmt, info->dst_fmt), ROWS)
#undef ROWS
}

static void Blit8888to8888PixelAlphaPSIMD(SDL_BlitInfo *info)
{
    SDL_PSIMD_CONSTANTS(k);
    const int width = info->dst_w;
    int height = info->dst_h;
    const Uint8 *src = info->src;
    Uint8 *dst = info->dst;
    const int ashift = info->src_fmt->Ashift;
    const psimd_t amask = AlphaMask(info->src_fmt), fill = AlphaMask(info->dst_fmt);

#define ROWS(order)                                                                                           \
    for (; height > 0; --height, src += info->src_pitch, dst += info->dst_pitch) {                            \
        psimd_rows_blend(k, (psimd_u32 *)dst, (const psimd_u32 *)src, width, order, ashift, amask, fill, 0);  \
    }
    FOR_THIS_ORDER(FindOrder(info->src_fmt, info->dst_fmt), ROWS)
#undef ROWS
}

// The source has no alpha, the surface has one for all pixels
static void Blit8888to8888SurfaceAlphaPSIMD(SDL_BlitInfo *info)
{
    SDL_PSIMD_CONSTANTS(k);
    const int width = info->dst_w;
    int height = info->dst_h;
    const Uint8 *src = info->src;
    Uint8 *dst = info->dst;
    const Uint32 alpha = info->a;
    const psimd_t fill = AlphaMask(info->dst_fmt);
    const int order = FindOrder(info->src_fmt, info->dst_fmt);

    if (order == PSIMD_ORDER_SAME && !(fill & 0xFFFFFF)) {
        // BlitRGBtoRGBSurfaceAlpha() makes the destination opaque
        for (; height > 0; --height, src += info->src_pitch, dst += info->dst_pitch) {
            if (alpha == 128) {
                psimd_rows_average(k, (psimd_u32 *)dst, (const psimd_u32 *)src, width, fill);
            } else {
                psimd_rows_surface_alpha(k, (psimd_u32 *)dst, (const psimd_u32 *)src, width, PSIMD_ORDER_SAME, alpha, fill, fill);
            }
        }
        return;
    }
    if (alpha == 0) {
        return;
    }
#define ROWS(order)                                                                                              \
    for (; height > 0; --height, src += info->src_pitch, dst += info->dst_pitch) {                               \
        psimd_rows_surface_alpha(k, (psimd_u32 *)dst, (const psimd_u32 *)src, width, order, alpha, fill, 0);     \
    }
    FOR_THIS_ORDER(order, ROWS)
#undef ROWS
}

// The rows of SDL_blit_auto.c: BLEND with modulation or scaling, ADD with or without scaling
static void Blit8888to8888GeneralPSIMD(SDL_BlitInfo *info)
{
    SDL_PSIMD_CONSTANTS(k);
    const SDL_PixelFormatDetails *srcfmt = info->src_fmt, *dstfmt = info->dst_fmt;
    const int flags = info->flags;
    const int order = FindOrder(srcfmt, dstfmt);
    const bool scale = (flags & SDL_COPY_NEAREST) != 0;
    const bool collect = scale || !srcfmt->Amask;
    const psimd_t amask = AlphaMask(srcfmt), fill = AlphaMask(dstfmt);
    const Uint32 opaque = srcfmt->Amask ? 0 : (Uint32)amask;
    Uint32 incx = 0, incy = 0, posy = 0;
    Uint32 mask, ashift;
    Uint8 *dst = info->dst;
    psimd_rows_format f;
    psimd_t buffer[64]; // 128 pixels
    int x, y, i;

    SDL_Get8888AlphaMaskAndShift(srcfmt, &mask, &ashift);
    f.src_shift[0] = srcfmt->Rshift;
    f.src_shift[1] = srcfmt->Gshift;
    f.src_shift[2] = srcfmt->Bshift;
    f.src_shift[3] = ashift;
    f.lane[0] = psimd_rows_lane(dstfmt->Rshift);
    f.lane[1] = psimd_rows_lane(dstfmt->Gshift);
    f.lane[2] = psimd_rows_lane(dstfmt->Bshift);
    f.mod[0] = info->r;
    f.mod[1] = info->g;
    f.mod[2] = info->b;
    f.mod[3] = (flags & SDL_COPY_MODULATE_ALPHA) ? info->a : 0xFF;
    f.fill = fill;

    if (scale) {
        incy = (Uint32)(((Uint64)info->src_h << 16) / info->dst_h);
        incx = (Uint32)(((Uint64)info->src_w << 16) / info->dst_w);
        posy = incy / 2;
    }
    for (y = 0; y < info->dst_h; ++y, dst += info->dst_pitch, posy += incy) {
        const Uint32 *row = (const Uint32 *)(info->src + (size_t)(scale ? (posy >> 16) : (Uint32)y) * info->src_pitch);
        Uint32 posx = incx / 2;
        int n;

        for (x = 0; x < info->dst_w; x += n) {
            const Uint32 *src = row;
            Uint32 *d = (Uint32 *)dst + x;

            if (collect) {
                // The pixels one behind the other and with an alpha, as the loops want them
                psimd_u32 *b = (psimd_u32 *)buffer;
                n = SDL_min(info->dst_w - x, (int)(sizeof(buffer) / 4));
                if (scale) {
                    for (i = 0; i < n; ++i, posx += incx) {
                        b[i] = row[posx >> 16] | opaque;
                    }
                } else {
                    for (i = 0; i < n; ++i) {
                        b[i] = row[x + i] | opaque;
                    }
                }
                src = b;
            } else {
                n = info->dst_w;
            }

            if (flags & SDL_COPY_MODULATE_COLOR) {
                psimd_rows_modulate(k, d, src, n, 1, &f);
            } else if (flags & SDL_COPY_MODULATE_ALPHA) {
                psimd_rows_modulate(k, d, src, n, 0, &f);
            } else if (flags & SDL_COPY_ADD) {
#define ROWS(order) psimd_rows_add(k, d, src, n, order, ashift, amask, fill)
                FOR_THIS_ORDER(order, ROWS)
#undef ROWS
            } else {
#define ROWS(order) psimd_rows_blend(k, d, src, n, order, ashift, amask, fill, 1)
                FOR_THIS_ORDER(order, ROWS)
#undef ROWS
            }
        }
    }
}

static void Blit1to1KeyPSIMD(SDL_BlitInfo *info)
{
    SDL_PSIMD_CONSTANTS(k);
    int height = info->dst_h;
    const Uint8 *src = info->src;
    Uint8 *dst = info->dst;

    for (; height > 0; --height, src += info->src_pitch, dst += info->dst_pitch) {
        psimd_rows_key8(k, dst, src, info->dst_w, info->colorkey);
    }
}

// SDL_blit_auto.c has functions for these; other formats go through SDL_Blit_Slow()
static bool HasGeneratedBlit(SDL_PixelFormat format)
{
    switch (format) {
    case SDL_PIXELFORMAT_XRGB8888:
    case SDL_PIXELFORMAT_XBGR8888:
    case SDL_PIXELFORMAT_ARGB8888:
    case SDL_PIXELFORMAT_RGBA8888:
    case SDL_PIXELFORMAT_ABGR8888:
    case SDL_PIXELFORMAT_BGRA8888:
        return true;
    default:
        return false;
    }
}

static bool Is8888(const SDL_PixelFormatDetails *fmt)
{
    return !SDL_ISPIXELFORMAT_FOURCC(fmt->format) && SDL_PIXELLAYOUT(fmt->format) == SDL_PACKEDLAYOUT_8888 && fmt->bytes_per_pixel == 4;
}

SDL_BlitFunc SDL_CalculateBlitPSIMD(SDL_Surface *surface)
{
    const SDL_BlitInfo *info = &surface->map.info;
    const SDL_PixelFormatDetails *srcfmt = info->src_fmt, *dstfmt = info->dst_fmt;
    const int flags = info->flags & ~SDL_COPY_RLE_MASK;

    if (srcfmt->format == SDL_PIXELFORMAT_INDEX8 && dstfmt->format == SDL_PIXELFORMAT_INDEX8) {
        if (flags == SDL_COPY_COLORKEY && !info->table && info->colorkey <= 0xFF) {
            return Blit1to1KeyPSIMD;
        }
        return NULL;
    }

    if (!Is8888(srcfmt) || !Is8888(dstfmt)) {
        return NULL;
    }

    if (flags == 0) {
        return Blit8888to8888PSIMD;
    }
    if (flags == SDL_COPY_BLEND && srcfmt->Amask) {
        return Blit8888to8888PixelAlphaPSIMD;
    }
    if (flags == (SDL_COPY_BLEND | SDL_COPY_MODULATE_ALPHA) && !srcfmt->Amask) {
        return Blit8888to8888SurfaceAlphaPSIMD;
    }

    if (HasGeneratedBlit(srcfmt->format) && HasGeneratedBlit(dstfmt->format)) {
        switch (flags) {
        case SDL_COPY_BLEND | SDL_COPY_NEAREST:
        case SDL_COPY_BLEND | SDL_COPY_MODULATE_COLOR:
        case SDL_COPY_BLEND | SDL_COPY_MODULATE_COLOR | SDL_COPY_NEAREST:
        case SDL_COPY_BLEND | SDL_COPY_MODULATE_COLOR | SDL_COPY_MODULATE_ALPHA:
        case SDL_COPY_BLEND | SDL_COPY_MODULATE_COLOR | SDL_COPY_MODULATE_ALPHA | SDL_COPY_NEAREST:
        case SDL_COPY_BLEND | SDL_COPY_MODULATE_ALPHA:
        case SDL_COPY_BLEND | SDL_COPY_MODULATE_ALPHA | SDL_COPY_NEAREST:
        case SDL_COPY_ADD:
        case SDL_COPY_ADD | SDL_COPY_NEAREST:
            return Blit8888to8888GeneralPSIMD;
        default:
            break; // Modulated ADD gained only 6 %
        }
    }
    return NULL;
}

// ---- rows for SDL_triangle.c

bool SDL_InitRowPSIMD(SDL_RowPSIMD *row, const SDL_PixelFormatDetails *srcfmt, const SDL_PixelFormatDetails *dstfmt, int flags, bool surface)
{
    if (!Is8888(srcfmt) || !Is8888(dstfmt) || (flags != 0 && flags != SDL_COPY_BLEND && flags != SDL_COPY_ADD)) {
        return false;
    }
    if (surface && (!srcfmt->Amask || flags == 0 ||
                    (flags == SDL_COPY_ADD && !(HasGeneratedBlit(srcfmt->format) && HasGeneratedBlit(dstfmt->format))))) {
        return false; // SDL_CalculateBlitPSIMD() has something else for these
    }

    row->order = FindOrder(srcfmt, dstfmt);
    row->flags = flags;
    row->apart = !surface;
    row->amask = AlphaMask(srcfmt);
    row->ashift = 0;
    while (!((row->amask >> row->ashift) & 1)) {
        row->ashift += 8;
    }
    row->fill = AlphaMask(dstfmt);
    row->clear = (!surface && !dstfmt->Amask) ? row->fill : 0;
    row->opaque = srcfmt->Amask ? 0 : (Uint32)row->amask;
    return row->order < PSIMD_ORDER_COUNT;
}

void SDL_DrawRowPSIMD(const SDL_RowPSIMD *row, Uint32 *dst, const Uint32 *src, int n)
{
    SDL_PSIMD_CONSTANTS(k);
    const psimd_t amask = row->amask, fill = row->fill;
    const int ashift = row->ashift;

    if (row->flags == SDL_COPY_BLEND) {
        if (row->apart) {
#define ROWS(order) psimd_rows_blend(k, dst, src, n, order, ashift, amask, fill, 1)
            FOR_THIS_ORDER(row->order, ROWS)
#undef ROWS
        } else {
#define ROWS(order) psimd_rows_blend(k, dst, src, n, order, ashift, amask, fill, 0)
            FOR_THIS_ORDER(row->order, ROWS)
#undef ROWS
        }
    } else if (row->flags == SDL_COPY_ADD) {
#define ROWS(order) psimd_rows_add(k, dst, src, n, order, ashift, amask, fill)
        FOR_THIS_ORDER(row->order, ROWS)
#undef ROWS
    } else {
#define ROWS(order) psimd_rows_copy(k, dst, src, n, order, 0)
        FOR_THIS_ORDER(row->order, ROWS)
#undef ROWS
    }
    if (row->clear) {
        psimd_rows_mask(dst, n, ~row->clear);
    }
}

void SDL_SetRowPixelPSIMD(SDL_RowPSIMD *row, Uint32 pixel)
{
    SDL_PSIMD_CONSTANTS(k);
    psimd_t x = 0;

    row->alpha = (pixel >> row->ashift) & 0xFF;
#define ROWS(order) x = psimd_rows_order(k, pixel, order) & k->lower
    FOR_THIS_ORDER(row->order, ROWS)
#undef ROWS
    if (row->flags == SDL_COPY_ADD) {
        // the part of psimd_rows_add() that is the same for every pixel
        x = psimd_rows_open(k, x & ~row->fill);
        x = psimd_rows_close_up(psimd_rows_div255_up(k, x * row->alpha));
    } else {
        x = (x | row->fill) & k->lower;
    }
    row->pixel = (Uint32)x;
}

void SDL_FillRowPSIMD(const SDL_RowPSIMD *row, Uint32 *dst, int n)
{
    SDL_PSIMD_CONSTANTS(k);

    if (row->alpha == 0) {
        return;
    }
    if (row->flags == SDL_COPY_ADD) {
        psimd_rows_fill_add(k, dst, n, PSIMD_TWO((psimd_t)row->pixel));
    } else if (row->alpha == 0xFF) {
        SDL_memset4(dst, row->pixel, n);
    } else {
        psimd_rows_fill_surface_alpha(k, dst, n, row->pixel, row->alpha);
    }
}

void SDL_ModulateRowPSIMD(Uint32 *pixels, int n, const Uint32 mod[4])
{
    SDL_PSIMD_CONSTANTS(k);
    psimd_rows_multiply(k, pixels, n, mod);
}

void SDL_ModulateRowStepsPSIMD(const SDL_RowPSIMD *row, Uint32 *pixels, int n, const Uint64 mod[4], const Uint64 step[4], int bits)
{
    SDL_PSIMD_CONSTANTS(k);
    const psimd_t m[4] = { mod[0], mod[1], mod[2], mod[3] }, s[4] = { step[0], step[1], step[2], step[3] };
    psimd_rows_multiply_steps(k, pixels, n, m, s, bits, row->flags ? (Uint32)row->amask : 0xFFFFFFFF);
}

void SDL_ColorRowStepsPSIMD(Uint32 *pixels, int n, const Uint64 color[4], const Uint64 step[4], int bits)
{
    const psimd_t c[4] = { color[0], color[1], color[2], color[3] }, s[4] = { step[0], step[1], step[2], step[3] };
    psimd_rows_steps(pixels, n, c, s, bits);
}

#endif // SDL_PSEUDO_SIMD
