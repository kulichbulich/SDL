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

#ifdef SDL_VIDEO_RENDER_SW

#include <limits.h>

#include "SDL_triangle.h"

#include "../../video/SDL_surface_c.h"

/* fixed points bits precision
 * Set to 1, so that it can start rendering with middle of a pixel precision.
 * It doesn't need to be increased.
 * But, if increased too much, it overflows (srcx, srcy) coordinates used for filling with texture.
 * (which could be turned to int64).
 */
#define FP_BITS 1

#define COLOR_EQ(c1, c2) ((c1).r == (c2).r && (c1).g == (c2).g && (c1).b == (c2).b && (c1).a == (c2).a)

/* The edge function of one edge is >= 0 on its inner side. The pixels of a row
 * that are outside are at the left end of the row for one or two of the edges,
 * and at the right end for the others.
 */
typedef struct
{
    Sint64 w; // the edge function at the first pixel that is not outside
    int skip; // how many pixels are outside
    int dx;   // how the edge function grows with each pixel into the row, >= 0
    int dy;   // ... and with each row
} TriangleEdge;

// n / area, rounded down, and what remains
typedef struct
{
    Sint64 whole;
    Sint64 rest; // 0 to area - 1
} TriangleQuotient;

// A coordinate of the texture or a channel of the color
typedef struct
{
    TriangleQuotient v; // at the pixel Triangle.x of the row
    TriangleQuotient dx, dy;
} TriangleValue;

typedef struct
{
    Sint64 area;
    Sint64 row[3]; // the Barycentric coordinates w0, w1, w2 at the first pixel
    int dx[3], dy[3];
    int width;
    int x;
    int num_values;
    TriangleEdge edges[3]; // the first one is on the left, the last one on the right
    bool two_left;         // where the other one is
    TriangleValue values[6];
} Triangle;

static void SDL_BlitTriangle_Slow(SDL_BlitInfo *info, Triangle *triangle, SDL_Rect dstrect, bool is_uniform,
                                  SDL_TextureAddressMode texture_address_mode_u,
                                  SDL_TextureAddressMode texture_address_mode_v);

#if 0
bool SDL_BlitTriangle(SDL_Surface *src, const SDL_Point srcpoints[3], SDL_Surface *dst, const SDL_Point dstpoints[3])
{
    int i;
    SDL_Point points[6];

    if (src == NULL || dst == NULL) {
        return false;
    }

    for (i = 0; i < 3; i++) {
        if (srcpoints[i].x < 0 || srcpoints[i].y < 0 || srcpoints[i].x >= src->w || srcpoints[i].y >= src->h) {
            return SDL_SetError("Values of 'srcpoints' out of bounds");
        }
    }

    points[0] = srcpoints[0];
    points[1] = dstpoints[0];
    points[2] = srcpoints[1];
    points[3] = dstpoints[1];
    points[4] = srcpoints[2];
    points[5] = dstpoints[2];
    for (i = 0; i < 3; i++) {
        trianglepoint_2_fixedpoint(&points[2 * i + 1]);
    }
    return SDL_SW_BlitTriangle(src, dst, points);
}

bool SDL_FillTriangle(SDL_Surface *dst, const SDL_Point points[3], Uint32 color)
{
    int i;
    SDL_Point points_tmp[3];
    if (dst == NULL) {
        return false;
    }
    for (i = 0; i < 3; i++) {
        points_tmp[i] = points[i];
        trianglepoint_2_fixedpoint(&points_tmp[i]);
    }
    return SDL_SW_FillTriangle(dst, points_tmp, SDL_BLENDMODE_NONE, color);
}
#endif

// cross product AB x AC
static Sint64 cross_product(const SDL_Point *a, const SDL_Point *b, int c_x, int c_y)
{
    return ((Sint64)(b->x - a->x)) * ((Sint64)(c_y - a->y)) - ((Sint64)(b->y - a->y)) * ((Sint64)(c_x - a->x));
}

// check for top left rules
static bool is_top_left(const SDL_Point *a, const SDL_Point *b, int is_clockwise)
{
    if (is_clockwise) {
        if (a->y == b->y && a->x < b->x) {
            return true;
        }
        if (b->y < a->y) {
            return true;
        }
    } else {
        if (a->y == b->y && b->x < a->x) {
            return true;
        }
        if (a->y < b->y) {
            return true;
        }
    }
    return false;
}

// x = (y << FP_BITS)
// prevent runtime error: left shift of negative value
#define PRECOMP(x, y)               \
        val = y;                    \
        if (val >= 0) {             \
            x = val << FP_BITS;     \
        } else {                    \
            val *= -1;              \
            x = val << FP_BITS;     \
            x *= -1;                \
        }

void trianglepoint_2_fixedpoint(SDL_Point *a)
{
    int val;
    PRECOMP(a->x, a->x);
    PRECOMP(a->y, a->y);
}

// bounding rect of three points (in fixed point)
static void bounding_rect_fixedpoint(const SDL_Point *a, const SDL_Point *b, const SDL_Point *c, SDL_Rect *r)
{
    int min_x = SDL_min(a->x, SDL_min(b->x, c->x));
    int max_x = SDL_max(a->x, SDL_max(b->x, c->x));
    int min_y = SDL_min(a->y, SDL_min(b->y, c->y));
    int max_y = SDL_max(a->y, SDL_max(b->y, c->y));
    // points are in fixed point, shift back
    r->x = min_x >> FP_BITS;
    r->y = min_y >> FP_BITS;
    r->w = (max_x - min_x) >> FP_BITS;
    r->h = (max_y - min_y) >> FP_BITS;
}

/* Triangle rendering, using Barycentric coordinates (w0, w1, w2)
 *
 * A pixel is in the triangle if all three are >= 0 (with a bias for the
 * top-left rule). The texture and the color are
 *     (w0 * value0 + w1 * value1 + w2 * value2) / area
 * rounded towards 0.
 *
 * Nothing of this is computed from scratch for a pixel. The ends of a row are
 * looked for from where they were in the row before, and the quotients are
 * added up together with their remainders, so they are exact.
 */
static void InitTriangle(Triangle *triangle, Sint64 area, int width,
                         Sint64 w0_row, Sint64 w1_row, Sint64 w2_row, int bias_w0, int bias_w1, int bias_w2,
                         int d2d1_y, int d1d2_x, int d0d2_y, int d2d0_x, int d1d0_y, int d0d1_x)
{
    int bias[3];
    int i, left = 0, right = 3;

    triangle->area = area;
    triangle->width = width;
    triangle->x = 0;
    triangle->num_values = 0;
    triangle->row[0] = w0_row;
    triangle->row[1] = w1_row;
    triangle->row[2] = w2_row;
    triangle->dx[0] = d2d1_y;
    triangle->dx[1] = d0d2_y;
    triangle->dx[2] = d1d0_y;
    triangle->dy[0] = d1d2_x;
    triangle->dy[1] = d2d0_x;
    triangle->dy[2] = d0d1_x;

    // The three dx are 0 together, so there is one > 0 and one < 0
    bias[0] = bias_w0;
    bias[1] = bias_w1;
    bias[2] = bias_w2;
    for (i = 0; i < 3; ++i) {
        const int dx = triangle->dx[i];
        TriangleEdge *edge = (dx >= 0) ? &triangle->edges[left++] : &triangle->edges[--right];
        edge->skip = 0;
        edge->dy = triangle->dy[i];
        edge->w = triangle->row[i] + bias[i] - edge->dy; // NextTriangleRow() adds it
        if (dx >= 0) {
            edge->dx = dx;
        } else {
            edge->dx = -dx;
            edge->w += (Sint64)(width - 1) * dx;
        }
    }
    triangle->two_left = (left == 2);
}

static TriangleQuotient DivideByArea(Sint64 n, Sint64 area)
{
    TriangleQuotient result;
    if (n >= INT_MIN && n <= INT_MAX && area <= INT_MAX) {
        // The usual case, and 32 bits are divided much faster on many processors
        result.whole = (int)n / (int)area;
        result.rest = (int)n % (int)area;
    } else {
        result.whole = n / area;
        result.rest = n % area;
    }
    if (result.rest < 0) {
        result.rest += area;
        --result.whole;
    }
    return result;
}

SDL_FORCE_INLINE void AddQuotient(TriangleQuotient *a, const TriangleQuotient *b, Sint64 area)
{
    a->whole += b->whole;
    a->rest += b->rest;
    if (a->rest >= area) {
        a->rest -= area;
        ++a->whole;
    }
}

SDL_FORCE_INLINE void SubtractQuotient(TriangleQuotient *a, const TriangleQuotient *b, Sint64 area)
{
    a->whole -= b->whole;
    a->rest -= b->rest;
    if (a->rest < 0) {
        a->rest += area;
        --a->whole;
    }
}

// Rounded towards 0, like a division
SDL_FORCE_INLINE int GetQuotient(const TriangleQuotient *a)
{
    return (int)(a->whole + (a->whole < 0 && a->rest != 0));
}

// (w0 * value0 + w1 * value1 + w2 * value2), for w = triangle->row, dx or dy
#define TRIANGLE_SUM(w, value0, value1, value2) \
    ((Sint64)(w)[0] * (value0) + (Sint64)(w)[1] * (value1) + (Sint64)(w)[2] * (value2))

// Another number that goes from value0 to value1 and value2 in the corners
static void AddTriangleValue(Triangle *triangle, int value0, int value1, int value2)
{
    const Sint64 area = triangle->area;
    TriangleValue *value = &triangle->values[triangle->num_values++];

    value->v = DivideByArea(TRIANGLE_SUM(triangle->row, value0, value1, value2), area);
    value->dx = DivideByArea(TRIANGLE_SUM(triangle->dx, value0, value1, value2), area);
    value->dy = DivideByArea(TRIANGLE_SUM(triangle->dy, value0, value1, value2), area);
    SubtractQuotient(&value->v, &value->dy, area); // NextTriangleRow() adds it
}

static void AddTriangleColors(Triangle *triangle, SDL_Color c0, SDL_Color c1, SDL_Color c2)
{
    AddTriangleValue(triangle, c0.r, c1.r, c2.r);
    AddTriangleValue(triangle, c0.g, c1.g, c2.g);
    AddTriangleValue(triangle, c0.b, c1.b, c2.b);
    AddTriangleValue(triangle, c0.a, c1.a, c2.a);
}

// The next row: how many pixels are outside now?
SDL_FORCE_INLINE int MoveTriangleEdge(TriangleEdge *edge, int width)
{
    const int dx = edge->dx;
    Sint64 w = edge->w + edge->dy;
    int skip = edge->skip;

    if (w < 0) {
        for (; w < 0 && skip < width; ++skip) {
            w += dx;
        }
    } else {
        for (; w >= dx && skip > 0; --skip) {
            w -= dx;
        }
    }
    edge->w = w;
    edge->skip = skip;
    return skip;
}

/* Goes to the next row, at first to the first one. The pixels from *begin to
 * *end - 1 are in the triangle and the values are those of *begin; false if
 * there is no such pixel.
 *
 * The end of an edge moves in one direction only, so this takes no more than
 * width + height steps for each edge in the whole triangle.
 */
static bool NextTriangleRow(Triangle *triangle, int *begin, int *end)
{
    const int width = triangle->width;
    // Not a loop, because every edge has its own pattern for the branch prediction
    int left = MoveTriangleEdge(&triangle->edges[0], width);
    const int middle = MoveTriangleEdge(&triangle->edges[1], width);
    int right = MoveTriangleEdge(&triangle->edges[2], width);
    int i;

    if (triangle->two_left) {
        left = SDL_max(left, middle);
    } else {
        right = SDL_max(right, middle);
    }
    right = width - right;

    for (i = 0; i < triangle->num_values; ++i) {
        TriangleValue *value = &triangle->values[i];
        AddQuotient(&value->v, &value->dy, triangle->area);
    }
    if (left >= right) {
        return false;
    }
    for (i = 0; i < triangle->num_values; ++i) {
        TriangleValue *value = &triangle->values[i];
        int x;
        for (x = triangle->x; x < left; ++x) {
            AddQuotient(&value->v, &value->dx, triangle->area);
        }
        for (; x > left; --x) {
            SubtractQuotient(&value->v, &value->dx, triangle->area);
        }
    }
    triangle->x = left;
    *begin = left;
    *end = right;
    return true;
}

// The rows: dptr is the first pixel, begin and end count from the left side of dstrect
#define TRIANGLE_BEGIN_ROWS                                     \
    {                                                           \
        int y, begin, end;                                      \
        for (y = 0; y < dstrect.h; ++y, dst_ptr += dst_pitch) { \
            if (NextTriangleRow(triangle, &begin, &end)) {      \
                Uint8 *dptr = (Uint8 *)dst_ptr + begin * dstbpp;

#define TRIANGLE_END_ROWS \
    }                     \
    }                     \
    }

// The pixels, with the texture coordinates of each one
#define TRIANGLE_BEGIN_TEXTURE_LOOP \
    TRIANGLE_BEGIN_ROWS             \
    TRIANGLE_BEGIN_TEXTURE_PIXELS

#define TRIANGLE_BEGIN_TEXTURE_PIXELS                                                         \
    const Sint64 divisor = triangle->area;                                                    \
    const TriangleQuotient tex_dx = triangle->values[0].dx, tex_dy = triangle->values[1].dx;  \
    TriangleQuotient tex_x = triangle->values[0].v, tex_y = triangle->values[1].v;            \
    for (; begin < end; ++begin, dptr += dstbpp,                                              \
                        AddQuotient(&tex_x, &tex_dx, divisor), AddQuotient(&tex_y, &tex_dy, divisor)) {

#define TRIANGLE_END_TEXTURE_LOOP \
    }                             \
    TRIANGLE_END_ROWS

// The pixels, with the color of each one; `colors` are the values of the color
#define TRIANGLE_BEGIN_COLOR_LOOP                                                               \
    TRIANGLE_BEGIN_ROWS                                                                         \
    TriangleQuotient color_r = colors[0].v, color_g = colors[1].v;                              \
    TriangleQuotient color_b = colors[2].v, color_a = colors[3].v;                              \
    for (; begin < end; ++begin, dptr += dstbpp) {                                              \
        const Uint32 color = SDL_MapRGBA(format, palette,                                       \
                                         (Uint8)GetQuotient(&color_r), (Uint8)GetQuotient(&color_g), \
                                         (Uint8)GetQuotient(&color_b), (Uint8)GetQuotient(&color_a)); \
        TRIANGLE_NEXT_COLOR

#define TRIANGLE_NEXT_COLOR                               \
    AddQuotient(&color_r, &colors[0].dx, triangle->area); \
    AddQuotient(&color_g, &colors[1].dx, triangle->area); \
    AddQuotient(&color_b, &colors[2].dx, triangle->area); \
    AddQuotient(&color_a, &colors[3].dx, triangle->area);

#define TRIANGLE_END_COLOR_LOOP \
    }                           \
    TRIANGLE_END_ROWS

// A texture coordinate that is outside of the texture
static int WrapTextureCoordinate(int coordinate, int size, SDL_TextureAddressMode mode)
{
    if (mode == SDL_TEXTURE_ADDRESS_CLAMP) {
        coordinate = (coordinate < 0) ? 0 : (size - 1);
    } else if (mode == SDL_TEXTURE_ADDRESS_WRAP) {
        if (coordinate >= 0 && !(size & (size - 1))) {
            return coordinate & (size - 1); // a power of 2
        }
        coordinate %= size;
        if (coordinate < 0) {
            coordinate += (size - 1);
        }
    }
    return coordinate;
}

#define TRIANGLE_GET_TEXTCOORD                                                       \
    int srcx = GetQuotient(&tex_x);                                                  \
    int srcy = GetQuotient(&tex_y);                                                  \
    if ((unsigned int)srcx >= (unsigned int)src_surface->w) {                        \
        srcx = WrapTextureCoordinate(srcx, src_surface->w, texture_address_mode_u);  \
    }                                                                                \
    if ((unsigned int)srcy >= (unsigned int)src_surface->h) {                        \
        srcy = WrapTextureCoordinate(srcy, src_surface->h, texture_address_mode_v);  \
    }

#ifdef SDL_PSEUDO_SIMD

/* Triangles between the 8888 formats: the pixels of a row are collected in a
 * buffer and drawn with the loops of SDL_blit_psimd.c.
 *
 * Here the quotients are single numbers with 42 bits behind the point, so a
 * pixel takes one addition for each. They are not exact, but always a little
 * too high: by more than 0 and less than 2 * slack (in units of the last bit).
 * A quotient that is not a whole number is at least 1 / area below the next one,
 * therefore the whole part is right as long as 2 * slack is less than that, and
 * InitTriangleFixedScale() refuses everything else.
 */
#define FIXED_BITS 42
#define FIXED_ONE  ((Sint64)1 << FIXED_BITS)
#define ROW_PIXELS 256 // in the buffer

typedef struct
{
    Uint64 row, dx, dy; // unsigned, because they may overflow outside of the triangle
} TriangleFixed;

typedef struct
{
    double one_area; // 1 / area
    Sint64 slack;
} TriangleFixedScale;

/* n * one_area. The error is less than |result| * 2^-9 + 1: three roundings of
 * at most 2^-53 (2^-52 if the application has changed the rounding), and the
 * rest is cut off. All the numbers have less than 52 bits, because several MIPS
 * processors leave the conversion of longer ones to the kernel. */
static bool GetFixed(Uint64 *result, Sint64 n, double one_area, int limit)
{
    double v;
    int whole;

    if (n <= -((Sint64)1 << 51) || n >= ((Sint64)1 << 51)) {
        return false;
    }
    v = (double)n * one_area;
    if (!(v > -limit && v < limit)) {
        return false;
    }
    whole = (int)v;
    *result = (Uint64)(whole * FIXED_ONE + (Sint64)((v - whole) * (double)FIXED_ONE));
    return true;
}

static bool InitTriangleFixedScale(TriangleFixedScale *scale, const Triangle *triangle, int height)
{
    /* The start is less than 2^20, so its error is less than 2^11 + 1. The steps are
     * less than 2^12, so the error of each one is less than 9. */
    scale->slack = 4096 + 16 * ((Sint64)triangle->width + height);
    if (scale->slack > ((Sint64)1 << 24) || triangle->area >= ((Sint64)1 << 36) ||
        2 * scale->slack * triangle->area >= FIXED_ONE) {
        return false;
    }
    scale->one_area = 1.0 / (double)triangle->area;
    return true;
}

static bool InitTriangleFixed(TriangleFixed *fixed, const TriangleFixedScale *scale, const Triangle *triangle, int value0, int value1, int value2)
{
    const int limit = 1 << 20, step_limit = 1 << 12;

    if (!GetFixed(&fixed->row, TRIANGLE_SUM(triangle->row, value0, value1, value2), scale->one_area, limit) ||
        !GetFixed(&fixed->dx, TRIANGLE_SUM(triangle->dx, value0, value1, value2), scale->one_area, step_limit) ||
        !GetFixed(&fixed->dy, TRIANGLE_SUM(triangle->dy, value0, value1, value2), scale->one_area, step_limit)) {
        return false;
    }
    fixed->row += scale->slack;
    return true;
}

// The colors in the order of the bytes in a pixel, from the lowest one
static bool InitTriangleFixedColors(TriangleFixed fixed[4], const TriangleFixedScale *scale, const Triangle *triangle, const SDL_PixelFormatDetails *fmt,
                                    SDL_Color c0, SDL_Color c1, SDL_Color c2)
{
    const int other = 6 - (fmt->Rshift + fmt->Gshift + fmt->Bshift) / 8; // the alpha or the unused byte
    return InitTriangleFixed(&fixed[fmt->Rshift / 8], scale, triangle, c0.r, c1.r, c2.r) &&
           InitTriangleFixed(&fixed[fmt->Gshift / 8], scale, triangle, c0.g, c1.g, c2.g) &&
           InitTriangleFixed(&fixed[fmt->Bshift / 8], scale, triangle, c0.b, c1.b, c2.b) &&
           InitTriangleFixed(&fixed[other], scale, triangle, c0.a, c1.a, c2.a);
}

// The colors at a pixel, and their steps
static void GetTriangleFixedColors(const TriangleFixed fixed[4], int x, Uint64 color[4], Uint64 step[4])
{
    int i;
    for (i = 0; i < 4; ++i) {
        color[i] = fixed[i].row + (Uint64)x * fixed[i].dx;
        step[i] = fixed[i].dx;
    }
}

static void NextTriangleFixedColors(TriangleFixed fixed[4])
{
    int i;
    for (i = 0; i < 4; ++i) {
        fixed[i].row += fixed[i].dy;
    }
}

// A texture coordinate, which may be outside of the texture
static int GetFixedCoordinate(Uint64 v, Sint64 slack, int size, SDL_TextureAddressMode mode)
{
    int coordinate = (int)((Sint64)v >> FIXED_BITS);
    if ((unsigned int)coordinate >= (unsigned int)size) {
        if (coordinate < 0 && (Sint64)(v & (FIXED_ONE - 1)) > 2 * slack) {
            ++coordinate; // rounded towards 0
        }
        if ((unsigned int)coordinate >= (unsigned int)size) {
            coordinate = WrapTextureCoordinate(coordinate, size, mode);
        }
    }
    return coordinate;
}

#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#define UNROLL_LOOP _Pragma("GCC unroll 4")
#else
#define UNROLL_LOOP
#endif

/* n pixels of the texture; both coordinates are inside of it. `opaque` is added to them.
   shift: the pitch is a power of 2, this one, and there is no need to multiply. Otherwise -1 */
static void CollectPixels(Uint32 *pixels, int n, const Uint8 *src, int pitch, int shift, Uint64 u, Uint64 v, Uint64 dx, Uint64 dy, Uint32 opaque)
{
    int i;
    if (shift >= 0) {
        const Uint64 mask = ~((Uint64)pitch - 1);
        shift = FIXED_BITS - shift;
        UNROLL_LOOP
        for (i = 0; i < n; ++i, u += dx, v += dy) {
            pixels[i] = *(const Uint32 *)(src + (int)((v >> shift) & mask) + ((int)(u >> FIXED_BITS) << 2)) | opaque;
        }
    } else {
        UNROLL_LOOP
        for (i = 0; i < n; ++i, u += dx, v += dy) {
            pixels[i] = *(const Uint32 *)(src + (int)(v >> FIXED_BITS) * pitch + ((int)(u >> FIXED_BITS) << 2)) | opaque;
        }
    }
}

static bool InRange(int a, int b, int c, int size)
{
    return (unsigned int)a < (unsigned int)size && (unsigned int)b < (unsigned int)size && (unsigned int)c < (unsigned int)size;
}

/* The same result as the copying loops in SDL_SW_BlitTriangle() if there is no
 * info, or as SDL_BlitTriangle_Slow(). False if it can't do it. */
static bool BlitTrianglePSIMD(const SDL_BlitInfo *info, SDL_Surface *src, SDL_Surface *dst, Triangle *triangle, SDL_Rect dstrect,
                              const SDL_Point *s0, const SDL_Point *s1, const SDL_Point *s2,
                              SDL_Color c0, SDL_Color c1, SDL_Color c2, bool is_uniform,
                              SDL_TextureAddressMode texture_address_mode_u,
                              SDL_TextureAddressMode texture_address_mode_v)
{
    const SDL_PixelFormatDetails *fmt = src->fmt;
    const int limit = 1 << 20;
    const int w = src->w, h = src->h, src_pitch = src->pitch;
    const Uint8 *src_pixels = (const Uint8 *)src->pixels;
    Uint8 *dst_ptr = (Uint8 *)dst->pixels + dstrect.x * 4 + dstrect.y * dst->pitch;
    // If the corners are in the texture, everything is
    const bool all_inside = InRange(s0->x, s1->x, s2->x, w) && InRange(s0->y, s1->y, s2->y, h);
    int y, begin, end, pitch_shift = -1;
    bool modulate = false;
    SDL_RowPSIMD row;
    TriangleFixedScale scale;
    TriangleFixed tex_x, tex_y, colors[4];
    Uint32 mod[4];
    Uint64 buffer[ROW_PIXELS / 2];

    if (info) {
        const int flags = info->flags & (SDL_COPY_BLEND | SDL_COPY_ADD | SDL_COPY_MOD | SDL_COPY_MUL);
        if ((info->flags & SDL_COPY_COLORKEY) || !SDL_InitRowPSIMD(&row, fmt, dst->fmt, flags, false)) {
            return false;
        }
        modulate = (info->flags & (SDL_COPY_MODULATE_COLOR | SDL_COPY_MODULATE_ALPHA)) != 0;
    }
    if (s0->x <= -limit || s0->x >= limit || s1->x <= -limit || s1->x >= limit || s2->x <= -limit || s2->x >= limit ||
        s0->y <= -limit || s0->y >= limit || s1->y <= -limit || s1->y >= limit || s2->y <= -limit || s2->y >= limit) {
        return false;
    }
    if (SDL_HasExactlyOneBitSet32((Uint32)src_pitch)) {
        pitch_shift = SDL_MostSignificantBitIndex32((Uint32)src_pitch);
    }
    if (!InitTriangleFixedScale(&scale, triangle, dstrect.h) ||
        !InitTriangleFixed(&tex_x, &scale, triangle, s0->x, s1->x, s2->x) ||
        !InitTriangleFixed(&tex_y, &scale, triangle, s0->y, s1->y, s2->y)) {
        return false;
    }
    if (modulate) {
        if (is_uniform) {
            mod[fmt->Rshift / 8] = c0.r;
            mod[fmt->Gshift / 8] = c0.g;
            mod[fmt->Bshift / 8] = c0.b;
            mod[6 - (fmt->Rshift + fmt->Gshift + fmt->Bshift) / 8] = c0.a;
        } else if (!InitTriangleFixedColors(colors, &scale, triangle, fmt, c0, c1, c2)) {
            return false;
        }
    }

    for (y = 0; y < dstrect.h; ++y, dst_ptr += dst->pitch) {
        if (NextTriangleRow(triangle, &begin, &end)) {
            const Uint64 dx = tex_x.dx, dy = tex_y.dx;
            Uint64 u = tex_x.row + (Uint64)begin * dx, v = tex_y.row + (Uint64)begin * dy;
            // If both ends of the row are in the texture, everything between them is
            const bool inside = all_inside ||
                                ((u >> FIXED_BITS) < (Uint64)w && ((u + (Uint64)(end - 1 - begin) * dx) >> FIXED_BITS) < (Uint64)w &&
                                 (v >> FIXED_BITS) < (Uint64)h && ((v + (Uint64)(end - 1 - begin) * dy) >> FIXED_BITS) < (Uint64)h);
            Uint32 *dptr = (Uint32 *)dst_ptr + begin;
            const Uint32 opaque = info ? row.opaque : 0;
            Uint64 color[4], step[4];
            int i, n;

            if (modulate && !is_uniform) {
                GetTriangleFixedColors(colors, begin, color, step);
            }
            for (; begin < end; begin += n, dptr += n) {
                Uint32 *pixels = info ? (Uint32 *)buffer : dptr;

                n = info ? SDL_min(end - begin, ROW_PIXELS) : (end - begin);
                if (inside) {
                    CollectPixels(pixels, n, src_pixels, src_pitch, pitch_shift, u, v, dx, dy, opaque);
                } else {
                    Uint64 tx = u, ty = v;
                    for (i = 0; i < n; ++i, tx += dx, ty += dy) {
                        const int srcx = GetFixedCoordinate(tx, scale.slack, w, texture_address_mode_u);
                        const int srcy = GetFixedCoordinate(ty, scale.slack, h, texture_address_mode_v);
                        pixels[i] = ((const Uint32 *)(src_pixels + srcy * src_pitch))[srcx] | opaque;
                    }
                }
                u += (Uint64)n * dx;
                v += (Uint64)n * dy;
                if (info) {
                    if (modulate) {
                        if (is_uniform) {
                            SDL_ModulateRowPSIMD(pixels, n, mod);
                        } else {
                            SDL_ModulateRowStepsPSIMD(&row, pixels, n, color, step, FIXED_BITS);
                            for (i = 0; i < 4; ++i) {
                                color[i] += (Uint64)n * step[i];
                            }
                        }
                    }
                    SDL_DrawRowPSIMD(&row, dptr, pixels, n);
                }
            }
        }
        tex_x.row += tex_x.dy;
        tex_y.row += tex_y.dy;
        if (modulate && !is_uniform) {
            NextTriangleFixedColors(colors);
        }
    }
    return true;
}

/* The same result as SDL_SW_FillTriangle(), but blended without an intermediate
 * surface. False if it can't do it. */
static bool FillTrianglePSIMD(SDL_Surface *dst, Triangle *triangle, SDL_Rect dstrect, SDL_BlendMode blend,
                              SDL_Color c0, SDL_Color c1, SDL_Color c2, bool is_uniform)
{
    const SDL_PixelFormatDetails *fmt = dst->fmt;
    Uint8 *dst_ptr = (Uint8 *)dst->pixels + dstrect.x * dst->fmt->bytes_per_pixel + dstrect.y * dst->pitch;
    int y, begin, end;
    SDL_RowPSIMD row;
    TriangleFixedScale scale;
    TriangleFixed colors[4];
    Uint64 buffer[ROW_PIXELS / 2];

    if (blend == SDL_BLENDMODE_NONE) {
        if (is_uniform || !SDL_InitRowPSIMD(&row, fmt, fmt, 0, false)) {
            return false;
        }
        if (!fmt->Amask) {
            c0.a = c1.a = c2.a = 0; // the unused byte
        }
    } else {
        if (!fmt->Amask) {
            fmt = SDL_GetPixelFormatDetails(SDL_PIXELFORMAT_ARGB8888);
        }
        if ((blend != SDL_BLENDMODE_BLEND && blend != SDL_BLENDMODE_ADD) || dst->colorspace != SDL_COLORSPACE_SRGB ||
            !SDL_InitRowPSIMD(&row, fmt, dst->fmt, blend == SDL_BLENDMODE_BLEND ? SDL_COPY_BLEND : SDL_COPY_ADD, true)) {
            return false;
        }
    }
    if (is_uniform) {
        SDL_SetRowPixelPSIMD(&row, SDL_MapRGBA(fmt, NULL, c0.r, c0.g, c0.b, c0.a));
    } else if (!InitTriangleFixedScale(&scale, triangle, dstrect.h) ||
               !InitTriangleFixedColors(colors, &scale, triangle, fmt, c0, c1, c2)) {
        return false;
    }

    for (y = 0; y < dstrect.h; ++y, dst_ptr += dst->pitch) {
        if (NextTriangleRow(triangle, &begin, &end)) {
            Uint32 *dptr = (Uint32 *)dst_ptr + begin;

            if (is_uniform) {
                SDL_FillRowPSIMD(&row, dptr, end - begin);
            } else {
                Uint64 color[4], step[4];
                int i, n;

                GetTriangleFixedColors(colors, begin, color, step);
                if (blend == SDL_BLENDMODE_NONE) {
                    SDL_ColorRowStepsPSIMD(dptr, end - begin, color, step, FIXED_BITS);
                } else {
                    for (; begin < end; begin += n, dptr += n) {
                        n = SDL_min(end - begin, ROW_PIXELS);
                        SDL_ColorRowStepsPSIMD((Uint32 *)buffer, n, color, step, FIXED_BITS);
                        for (i = 0; i < 4; ++i) {
                            color[i] += (Uint64)n * step[i];
                        }
                        SDL_DrawRowPSIMD(&row, dptr, (const Uint32 *)buffer, n);
                    }
                }
            }
        }
        if (!is_uniform) {
            NextTriangleFixedColors(colors);
        }
    }
    return true;
}

#endif // SDL_PSEUDO_SIMD

bool SDL_SW_FillTriangle(SDL_Surface *dst, SDL_Point *d0, SDL_Point *d1, SDL_Point *d2, SDL_BlendMode blend, SDL_Color c0, SDL_Color c1, SDL_Color c2)
{
    bool result = true;
    int dst_locked = 0;

    SDL_Rect dstrect;

    int dstbpp;
    Uint8 *dst_ptr;
    int dst_pitch;

    Sint64 area;
    int is_clockwise;

    int d2d1_y, d1d2_x, d0d2_y, d2d0_x, d1d0_y, d0d1_x;
    Sint64 w0_row, w1_row, w2_row;
    int bias_w0, bias_w1, bias_w2;

    bool is_uniform;

    Triangle info, *triangle = &info;

    SDL_Surface *tmp = NULL;

    if (!SDL_SurfaceValid(dst)) {
        return false;
    }

    area = cross_product(d0, d1, d2->x, d2->y);

    is_uniform = COLOR_EQ(c0, c1) && COLOR_EQ(c1, c2);

    // Flat triangle
    if (area == 0) {
        return true;
    }

    // Lock the destination, if needed
    if (SDL_MUSTLOCK(dst)) {
        if (!SDL_LockSurface(dst)) {
            result = false;
            goto end;
        } else {
            dst_locked = 1;
        }
    }

    bounding_rect_fixedpoint(d0, d1, d2, &dstrect);

    {
        // Clip triangle rect with surface rect
        SDL_Rect rect;
        rect.x = 0;
        rect.y = 0;
        rect.w = dst->w;
        rect.h = dst->h;
        SDL_GetRectIntersection(&dstrect, &rect, &dstrect);
    }

    {
        // Clip triangle with surface clip rect
        SDL_Rect rect;
        SDL_GetSurfaceClipRect(dst, &rect);
        SDL_GetRectIntersection(&dstrect, &rect, &dstrect);
    }

    if (SDL_RectEmpty(&dstrect)) {
        goto end;
    }

    is_clockwise = area > 0;
    if (area < 0) {
        area = -area;
    }

    {
        int val;
        PRECOMP(d2d1_y, d1->y - d2->y);
        PRECOMP(d0d2_y, d2->y - d0->y);
        PRECOMP(d1d0_y, d0->y - d1->y);
        PRECOMP(d1d2_x, d2->x - d1->x);
        PRECOMP(d2d0_x, d0->x - d2->x);
        PRECOMP(d0d1_x, d1->x - d0->x);
    }

    // Starting point for rendering, at the middle of a pixel
    {
        SDL_Point p;
        p.x = dstrect.x;
        p.y = dstrect.y;
        trianglepoint_2_fixedpoint(&p);
        p.x += (1 << FP_BITS) / 2;
        p.y += (1 << FP_BITS) / 2;
        w0_row = cross_product(d1, d2, p.x, p.y);
        w1_row = cross_product(d2, d0, p.x, p.y);
        w2_row = cross_product(d0, d1, p.x, p.y);
    }

    // Handle anti-clockwise triangles
    if (!is_clockwise) {
        d2d1_y *= -1;
        d0d2_y *= -1;
        d1d0_y *= -1;
        d1d2_x *= -1;
        d2d0_x *= -1;
        d0d1_x *= -1;
        w0_row *= -1;
        w1_row *= -1;
        w2_row *= -1;
    }

    // Add a bias to respect top-left rasterization rule
    bias_w0 = (is_top_left(d1, d2, is_clockwise) ? 0 : -1);
    bias_w1 = (is_top_left(d2, d0, is_clockwise) ? 0 : -1);
    bias_w2 = (is_top_left(d0, d1, is_clockwise) ? 0 : -1);

    InitTriangle(triangle, area, dstrect.w, w0_row, w1_row, w2_row, bias_w0, bias_w1, bias_w2,
                 d2d1_y, d1d2_x, d0d2_y, d2d0_x, d1d0_y, d0d1_x);

#ifdef SDL_PSEUDO_SIMD
    if (FillTrianglePSIMD(dst, triangle, dstrect, blend, c0, c1, c2, is_uniform)) {
        goto end;
    }
#endif

    if (blend != SDL_BLENDMODE_NONE) {
        SDL_PixelFormat format = dst->format;

        // need an alpha format
        if (!SDL_ISPIXELFORMAT_ALPHA(format)) {
            format = SDL_PIXELFORMAT_ARGB8888;
        }

        // Use an intermediate surface
        tmp = SDL_CreateSurfaceZeroed(dstrect.w, dstrect.h, format);
        if (!tmp) {
            result = false;
            goto end;
        }

        if (blend == SDL_BLENDMODE_MOD) {
            Uint32 c = SDL_MapSurfaceRGBA(tmp, 255, 255, 255, 255);
            SDL_FillSurfaceRect(tmp, NULL, c);
        }

        SDL_SetSurfaceBlendMode(tmp, blend);

        dstbpp = tmp->fmt->bytes_per_pixel;
        dst_ptr = (Uint8 *)tmp->pixels;
        dst_pitch = tmp->pitch;

    } else {
        // Write directly to destination surface
        dstbpp = dst->fmt->bytes_per_pixel;
        dst_ptr = (Uint8 *)dst->pixels + dstrect.x * dstbpp + dstrect.y * dst->pitch;
        dst_pitch = dst->pitch;
    }

    if (is_uniform) {
        Uint32 color;
        if (tmp) {
            color = SDL_MapSurfaceRGBA(tmp, c0.r, c0.g, c0.b, c0.a);
        } else {
            color = SDL_MapSurfaceRGBA(dst, c0.r, c0.g, c0.b, c0.a);
        }

        TRIANGLE_BEGIN_ROWS
        {
            const int n = end - begin;
            int i;
            switch (dstbpp) {
            case 4:
                if (n >= 16) {
                    SDL_memset4(dptr, color, n);
                } else { // not worth a function call
                    for (i = 0; i < n; ++i) {
                        ((Uint32 *)dptr)[i] = color;
                    }
                }
                break;
            case 3:
                for (i = 0; i < n; ++i, dptr += 3) {
                    const Uint8 *s = (const Uint8 *)&color;
                    dptr[0] = s[0];
                    dptr[1] = s[1];
                    dptr[2] = s[2];
                }
                break;
            case 2:
                for (i = 0; i < n; ++i) {
                    ((Uint16 *)dptr)[i] = (Uint16)color;
                }
                break;
            case 1:
                SDL_memset(dptr, (Uint8)color, n);
                break;
            default:
                break;
            }
        }
        TRIANGLE_END_ROWS
    } else {
        const SDL_PixelFormatDetails *format;
        SDL_Palette *palette;
        const TriangleValue *colors = triangle->values;

        AddTriangleColors(triangle, c0, c1, c2);
        if (tmp) {
            format = tmp->fmt;
            palette = tmp->palette;
        } else {
            format = dst->fmt;
            palette = dst->palette;
        }
        if (dstbpp == 4) {
            TRIANGLE_BEGIN_COLOR_LOOP
            {
                *(Uint32 *)dptr = color;
            }
            TRIANGLE_END_COLOR_LOOP
        } else if (dstbpp == 3) {
            TRIANGLE_BEGIN_COLOR_LOOP
            {
                Uint8 *s = (Uint8 *)&color;
                dptr[0] = s[0];
                dptr[1] = s[1];
                dptr[2] = s[2];
            }
            TRIANGLE_END_COLOR_LOOP
        } else if (dstbpp == 2) {
            TRIANGLE_BEGIN_COLOR_LOOP
            {
                *(Uint16 *)dptr = (Uint16)color;
            }
            TRIANGLE_END_COLOR_LOOP
        } else if (dstbpp == 1) {
            TRIANGLE_BEGIN_COLOR_LOOP
            {
                *dptr = (Uint8)color;
            }
            TRIANGLE_END_COLOR_LOOP
        }
    }

    if (tmp) {
        SDL_BlitSurface(tmp, NULL, dst, &dstrect);
        SDL_DestroySurface(tmp);
    }

end:
    if (dst_locked) {
        SDL_UnlockSurface(dst);
    }

    return result;
}

bool SDL_SW_BlitTriangle(
    SDL_Surface *src,
    SDL_Point *s0, SDL_Point *s1, SDL_Point *s2,
    SDL_Surface *dst,
    SDL_Point *d0, SDL_Point *d1, SDL_Point *d2,
    SDL_Color c0, SDL_Color c1, SDL_Color c2,
    SDL_TextureAddressMode texture_address_mode_u,
    SDL_TextureAddressMode texture_address_mode_v)
{
    bool result = true;
    SDL_Surface *src_surface = src;
    int src_locked = 0;
    int dst_locked = 0;

    SDL_BlendMode blend;

    SDL_Rect dstrect;

    int dstbpp;
    Uint8 *dst_ptr;
    int dst_pitch;

    const int *src_ptr;
    int src_pitch;

    Sint64 area, tmp64;
    int is_clockwise;

    int d2d1_y, d1d2_x, d0d2_y, d2d0_x, d1d0_y, d0d1_x;

    Sint64 w0_row, w1_row, w2_row;
    int bias_w0, bias_w1, bias_w2;

    bool is_uniform;

    bool has_modulation;

    Triangle triangle_info, *triangle = &triangle_info;

    CHECK_PARAM(!SDL_SurfaceValid(src)) {
        return SDL_InvalidParamError("src");
    }
    CHECK_PARAM(!SDL_SurfaceValid(dst)) {
        return SDL_InvalidParamError("dst");
    }

    area = cross_product(d0, d1, d2->x, d2->y);

    // Flat triangle
    if (area == 0) {
        return true;
    }

    // Lock the destination, if needed
    if (SDL_MUSTLOCK(dst)) {
        if (!SDL_LockSurface(dst)) {
            result = false;
            goto end;
        } else {
            dst_locked = 1;
        }
    }

    // Lock the source, if needed
    if (SDL_MUSTLOCK(src)) {
        if (!SDL_LockSurface(src)) {
            result = false;
            goto end;
        } else {
            src_locked = 1;
        }
    }

    is_uniform = COLOR_EQ(c0, c1) && COLOR_EQ(c1, c2);

    bounding_rect_fixedpoint(d0, d1, d2, &dstrect);

    SDL_GetSurfaceBlendMode(src, &blend);

    if (is_uniform) {
        // SDL_GetSurfaceColorMod(src, &r, &g, &b);
        has_modulation = c0.r != 255 || c0.g != 255 || c0.b != 255 || c0.a != 255;
    } else {
        has_modulation = true;
    }

    {
        // Clip triangle with surface clip rect
        SDL_Rect rect;
        SDL_GetSurfaceClipRect(dst, &rect);
        SDL_GetRectIntersection(&dstrect, &rect, &dstrect);
    }

    if (SDL_RectEmpty(&dstrect)) {
        goto end;
    }

    // Set destination pointer
    dstbpp = dst->fmt->bytes_per_pixel;
    dst_ptr = (Uint8 *)dst->pixels + dstrect.x * dstbpp + dstrect.y * dst->pitch;
    dst_pitch = dst->pitch;

    // Set source pointer
    src_ptr = (const int *)src->pixels;
    src_pitch = src->pitch;

    is_clockwise = area > 0;
    if (area < 0) {
        area = -area;
    }

    {
        int val;
        PRECOMP(d2d1_y, d1->y - d2->y);
        PRECOMP(d0d2_y, d2->y - d0->y);
        PRECOMP(d1d0_y, d0->y - d1->y);
        PRECOMP(d1d2_x, d2->x - d1->x);
        PRECOMP(d2d0_x, d0->x - d2->x);
        PRECOMP(d0d1_x, d1->x - d0->x);
    }

    // Starting point for rendering, at the middle of a pixel
    {
        SDL_Point p;
        p.x = dstrect.x;
        p.y = dstrect.y;
        trianglepoint_2_fixedpoint(&p);
        p.x += (1 << FP_BITS) / 2;
        p.y += (1 << FP_BITS) / 2;
        w0_row = cross_product(d1, d2, p.x, p.y);
        w1_row = cross_product(d2, d0, p.x, p.y);
        w2_row = cross_product(d0, d1, p.x, p.y);
    }

    // Handle anti-clockwise triangles
    if (!is_clockwise) {
        d2d1_y *= -1;
        d0d2_y *= -1;
        d1d0_y *= -1;
        d1d2_x *= -1;
        d2d0_x *= -1;
        d0d1_x *= -1;
        w0_row *= -1;
        w1_row *= -1;
        w2_row *= -1;
    }

    // Add a bias to respect top-left rasterization rule
    bias_w0 = (is_top_left(d1, d2, is_clockwise) ? 0 : -1);
    bias_w1 = (is_top_left(d2, d0, is_clockwise) ? 0 : -1);
    bias_w2 = (is_top_left(d0, d1, is_clockwise) ? 0 : -1);

    // The sums of AddTriangleValue() are of this size
    tmp64 = s2->x * area;
    if (tmp64 < INT_MIN || tmp64 > INT_MAX) {
        result = SDL_SetError("triangle area overflow");
        goto end;
    }
    tmp64 = s2->y * area;
    if (tmp64 < INT_MIN || tmp64 > INT_MAX) {
        result = SDL_SetError("triangle area overflow");
        goto end;
    }

    InitTriangle(triangle, area, dstrect.w, w0_row, w1_row, w2_row, bias_w0, bias_w1, bias_w2,
                 d2d1_y, d1d2_x, d0d2_y, d2d0_x, d1d0_y, d0d1_x);

    if (blend != SDL_BLENDMODE_NONE || src->format != dst->format || has_modulation || !is_uniform) {
        // Use SDL_BlitTriangle_Slow

        SDL_BlitInfo *info = &src->map.info;
        SDL_BlitInfo tmp_info;

        SDL_zero(tmp_info);

        tmp_info.src_fmt = src->fmt;
        tmp_info.dst_fmt = dst->fmt;
        tmp_info.flags = info->flags;
        /*
        tmp_info.r = info->r;
        tmp_info.g = info->g;
        tmp_info.b = info->b;
        tmp_info.a = info->a;
        */
        tmp_info.r = c0.r;
        tmp_info.g = c0.g;
        tmp_info.b = c0.b;
        tmp_info.a = c0.a;

        tmp_info.flags &= ~(SDL_COPY_MODULATE_COLOR | SDL_COPY_MODULATE_ALPHA);

        if (c0.r != 255 || c1.r != 255 || c2.r != 255 ||
            c0.g != 255 || c1.g != 255 || c2.g != 255 ||
            c0.b != 255 || c1.b != 255 || c2.b != 255) {
            tmp_info.flags |= SDL_COPY_MODULATE_COLOR;
        }

        if (c0.a != 255 || c1.a != 255 || c2.a != 255) {
            tmp_info.flags |= SDL_COPY_MODULATE_ALPHA;
        }

        tmp_info.colorkey = info->colorkey;

        // src
        tmp_info.src_surface = src_surface;
        tmp_info.src = (Uint8 *)src_ptr;
        tmp_info.src_pitch = src_pitch;

        // dst
        tmp_info.dst = dst_ptr;
        tmp_info.dst_pitch = dst_pitch;

#define CHECK_INT_RANGE(X) \
    if ((X) < INT_MIN || (X) > INT_MAX) { \
        result = SDL_SetError("integer overflow (%s = %" SDL_PRIs64 ")", #X, X); \
        goto end; \
    }
        CHECK_INT_RANGE(area);
        CHECK_INT_RANGE(w0_row);
        CHECK_INT_RANGE(w1_row);
        CHECK_INT_RANGE(w2_row);

#ifdef SDL_PSEUDO_SIMD
        if (BlitTrianglePSIMD(&tmp_info, src, dst, triangle, dstrect, s0, s1, s2, c0, c1, c2, is_uniform,
                              texture_address_mode_u, texture_address_mode_v)) {
            goto end;
        }
#endif
        AddTriangleValue(triangle, s0->x, s1->x, s2->x);
        AddTriangleValue(triangle, s0->y, s1->y, s2->y);
        if (!is_uniform) {
            AddTriangleColors(triangle, c0, c1, c2);
        }
        SDL_BlitTriangle_Slow(&tmp_info, triangle, dstrect, is_uniform, texture_address_mode_u, texture_address_mode_v);

        goto end;
    }

#ifdef SDL_PSEUDO_SIMD
    if (dstbpp == 4 && BlitTrianglePSIMD(NULL, src, dst, triangle, dstrect, s0, s1, s2, c0, c1, c2, is_uniform,
                                         texture_address_mode_u, texture_address_mode_v)) {
        goto end;
    }
#endif
    AddTriangleValue(triangle, s0->x, s1->x, s2->x);
    AddTriangleValue(triangle, s0->y, s1->y, s2->y);

    if (dstbpp == 4) {
        TRIANGLE_BEGIN_TEXTURE_LOOP
        {
            TRIANGLE_GET_TEXTCOORD
            Uint32 *sptr = (Uint32 *)((Uint8 *)src_ptr + srcy * src_pitch);
            *(Uint32 *)dptr = sptr[srcx];
        }
        TRIANGLE_END_TEXTURE_LOOP
    } else if (dstbpp == 3) {
        TRIANGLE_BEGIN_TEXTURE_LOOP
        {
            TRIANGLE_GET_TEXTCOORD
            Uint8 *sptr = (Uint8 *)src_ptr + srcy * src_pitch;
            dptr[0] = sptr[3 * srcx];
            dptr[1] = sptr[3 * srcx + 1];
            dptr[2] = sptr[3 * srcx + 2];
        }
        TRIANGLE_END_TEXTURE_LOOP
    } else if (dstbpp == 2) {
        TRIANGLE_BEGIN_TEXTURE_LOOP
        {
            TRIANGLE_GET_TEXTCOORD
            Uint16 *sptr = (Uint16 *)((Uint8 *)src_ptr + srcy * src_pitch);
            *(Uint16 *)dptr = sptr[srcx];
        }
        TRIANGLE_END_TEXTURE_LOOP
    } else if (dstbpp == 1) {
        TRIANGLE_BEGIN_TEXTURE_LOOP
        {
            TRIANGLE_GET_TEXTCOORD
            Uint8 *sptr = (Uint8 *)src_ptr + srcy * src_pitch;
            *dptr = sptr[srcx];
        }
        TRIANGLE_END_TEXTURE_LOOP
    }

end:
    if (dst_locked) {
        SDL_UnlockSurface(dst);
    }
    if (src_locked) {
        SDL_UnlockSurface(src);
    }

    return result;
}

#define FORMAT_ALPHA                0
#define FORMAT_NO_ALPHA             -1
#define FORMAT_INDEX8               -2
#define FORMAT_2101010              1
#define FORMAT_INDEXED(format)      format == FORMAT_INDEX8
#define FORMAT_HAS_ALPHA(format)    format == 0
#define FORMAT_HAS_NO_ALPHA(format) format < 0
static int detect_format(const SDL_PixelFormatDetails *pf)
{
    if (SDL_ISPIXELFORMAT_INDEXED(pf->format)) {
        return FORMAT_INDEX8;
    } if (pf->format == SDL_PIXELFORMAT_ARGB2101010) {
        return FORMAT_2101010;
    } else if (pf->Amask) {
        return FORMAT_ALPHA;
    } else {
        return FORMAT_NO_ALPHA;
    }
}

static void SDL_BlitTriangle_Slow(SDL_BlitInfo *info, Triangle *triangle, SDL_Rect dstrect, bool is_uniform,
                                  SDL_TextureAddressMode texture_address_mode_u,
                                  SDL_TextureAddressMode texture_address_mode_v)
{
    SDL_Surface *src_surface = info->src_surface;
    SDL_Palette *palette = src_surface->palette;
    const int flags = info->flags;
    Uint32 modulateR = info->r;
    Uint32 modulateG = info->g;
    Uint32 modulateB = info->b;
    Uint32 modulateA = info->a;
    Uint32 srcpixel;
    Uint32 srcR, srcG, srcB, srcA;
    Uint32 dstpixel;
    Uint32 dstR, dstG, dstB, dstA;
    const SDL_PixelFormatDetails *src_fmt = info->src_fmt;
    const SDL_PixelFormatDetails *dst_fmt = info->dst_fmt;
    int srcbpp = src_fmt->bytes_per_pixel;
    int dstbpp = dst_fmt->bytes_per_pixel;
    int srcfmt_val;
    int dstfmt_val;
    Uint32 rgbmask = ~src_fmt->Amask;
    Uint32 ckey = info->colorkey & rgbmask;

    Uint8 *dst_ptr = info->dst;
    int dst_pitch = info->dst_pitch;

    const TriangleValue *colors = triangle->values + 2;

    srcfmt_val = detect_format(src_fmt);
    dstfmt_val = detect_format(dst_fmt);

    TRIANGLE_BEGIN_ROWS
    TriangleQuotient color_r = { 0, 0 }, color_g = { 0, 0 }, color_b = { 0, 0 }, color_a = { 0, 0 };
    if (!is_uniform) {
        color_r = colors[0].v;
        color_g = colors[1].v;
        color_b = colors[2].v;
        color_a = colors[3].v;
    }
    TRIANGLE_BEGIN_TEXTURE_PIXELS
    {
        Uint8 *src;
        Uint8 *dst = dptr;

        if (!is_uniform) {
            modulateR = GetQuotient(&color_r);
            modulateG = GetQuotient(&color_g);
            modulateB = GetQuotient(&color_b);
            modulateA = GetQuotient(&color_a);
            TRIANGLE_NEXT_COLOR
        }

        TRIANGLE_GET_TEXTCOORD
        src = (info->src + (srcy * info->src_pitch) + (srcx * srcbpp));
        if (FORMAT_INDEXED(srcfmt_val)) {
            srcpixel = *src;
            const SDL_Color *color = &palette->colors[srcpixel];
            srcR = color->r;
            srcG = color->g;
            srcB = color->b;
            srcA = color->a;
        } else if (FORMAT_HAS_ALPHA(srcfmt_val)) {
            DISEMBLE_RGBA(src, srcbpp, src_fmt, srcpixel, srcR, srcG, srcB, srcA);
        } else if (FORMAT_HAS_NO_ALPHA(srcfmt_val)) {
            DISEMBLE_RGB(src, srcbpp, src_fmt, srcpixel, srcR, srcG, srcB);
            srcA = 0xFF;
        } else {
            // SDL_PIXELFORMAT_ARGB2101010
            srcpixel = *((Uint32 *)(src));
            RGBA_FROM_ARGB2101010(srcpixel, srcR, srcG, srcB, srcA);
        }
        if (flags & SDL_COPY_COLORKEY) {
            // srcpixel isn't set for 24 bpp
            if (srcbpp == 3) {
                srcpixel = (srcR << src_fmt->Rshift) |
                           (srcG << src_fmt->Gshift) | (srcB << src_fmt->Bshift);
            }
            if ((srcpixel & rgbmask) == ckey) {
                continue;
            }
        }
        if ((flags & (SDL_COPY_BLEND | SDL_COPY_ADD | SDL_COPY_MOD | SDL_COPY_MUL))) {
            if (FORMAT_HAS_ALPHA(dstfmt_val)) {
                DISEMBLE_RGBA(dst, dstbpp, dst_fmt, dstpixel, dstR, dstG, dstB, dstA);
            } else if (FORMAT_HAS_NO_ALPHA(dstfmt_val)) {
                DISEMBLE_RGB(dst, dstbpp, dst_fmt, dstpixel, dstR, dstG, dstB);
                dstA = 0xFF;
            } else {
                // SDL_PIXELFORMAT_ARGB2101010
                dstpixel = *((Uint32 *) (dst));
                RGBA_FROM_ARGB2101010(dstpixel, dstR, dstG, dstB, dstA);
            }
        } else {
            // don't care
            dstR = dstG = dstB = dstA = 0;
        }

        if (flags & SDL_COPY_MODULATE_COLOR) {
            srcR = (srcR * modulateR) / 255;
            srcG = (srcG * modulateG) / 255;
            srcB = (srcB * modulateB) / 255;
        }
        if (flags & SDL_COPY_MODULATE_ALPHA) {
            srcA = (srcA * modulateA) / 255;
        }
        if (flags & (SDL_COPY_BLEND | SDL_COPY_ADD)) {
            // This goes away if we ever use premultiplied alpha
            if (srcA < 255) {
                srcR = (srcR * srcA) / 255;
                srcG = (srcG * srcA) / 255;
                srcB = (srcB * srcA) / 255;
            }
        }
        switch (flags & (SDL_COPY_BLEND | SDL_COPY_ADD | SDL_COPY_MOD | SDL_COPY_MUL)) {
        case 0:
            dstR = srcR;
            dstG = srcG;
            dstB = srcB;
            dstA = srcA;
            break;
        case SDL_COPY_BLEND:
            dstR = srcR + ((255 - srcA) * dstR) / 255;
            dstG = srcG + ((255 - srcA) * dstG) / 255;
            dstB = srcB + ((255 - srcA) * dstB) / 255;
            dstA = srcA + ((255 - srcA) * dstA) / 255;
            break;
        case SDL_COPY_ADD:
            dstR = srcR + dstR;
            if (dstR > 255) {
                dstR = 255;
            }
            dstG = srcG + dstG;
            if (dstG > 255) {
                dstG = 255;
            }
            dstB = srcB + dstB;
            if (dstB > 255) {
                dstB = 255;
            }
            break;
        case SDL_COPY_MOD:
            dstR = (srcR * dstR) / 255;
            dstG = (srcG * dstG) / 255;
            dstB = (srcB * dstB) / 255;
            break;
        case SDL_COPY_MUL:
            dstR = ((srcR * dstR) + (dstR * (255 - srcA))) / 255;
            if (dstR > 255) {
                dstR = 255;
            }
            dstG = ((srcG * dstG) + (dstG * (255 - srcA))) / 255;
            if (dstG > 255) {
                dstG = 255;
            }
            dstB = ((srcB * dstB) + (dstB * (255 - srcA))) / 255;
            if (dstB > 255) {
                dstB = 255;
            }
            break;
        }
        if (FORMAT_HAS_ALPHA(dstfmt_val)) {
            ASSEMBLE_RGBA(dst, dstbpp, dst_fmt, dstR, dstG, dstB, dstA);
        } else if (FORMAT_HAS_NO_ALPHA(dstfmt_val)) {
            ASSEMBLE_RGB(dst, dstbpp, dst_fmt, dstR, dstG, dstB);
        } else {
            // SDL_PIXELFORMAT_ARGB2101010
            Uint32 pixelvalue;
            ARGB2101010_FROM_RGBA(pixelvalue, dstR, dstG, dstB, dstA);
            *(Uint32 *)dst = pixelvalue;
        }
    }
    TRIANGLE_END_TEXTURE_LOOP
}

#endif // SDL_VIDEO_RENDER_SW
