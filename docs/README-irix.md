# SGI IRIX

SDL runs on IRIX 6.5 with the n32 ABI. It is built on another machine with a GCC cross toolchain, [SGI_Toolchain](https://github.com/kulichbulich/SGI_Toolchain) (GCC 16.2).

## Building

```sh
git submodule update --init external/mips-pseudo-simd
. /opt/irix-gcc-16.2.0-n32/env.sh
cmake -S . -B build-irix -DCMAKE_TOOLCHAIN_FILE=build-scripts/cmake-toolchain-irix.cmake
cmake --build build-irix
```

Instead of sourcing `env.sh` you can set `IRIX_GCC_PREFIX` to the directory of the toolchain, as an environment variable or a CMake variable.

| Option | Default | Meaning |
|---|---|---|
| `IRIX_ARCH` | `mips3` | `mips3` runs on every machine that runs IRIX 6.5. `mips4` needs an R5000, R8000, R10000 or newer. |
| `IRIX_TUNE` | `r5000` | The processor for `-mtune`. The default is a good choice for the R10000 too. |
| `SDL_PSEUDO_SIMD` | `ON` if the submodule is there | Faster pixel and audio loops, see below. |
| `SDL_X11_SGIVC` | `ON` | Display modes in fullscreen, see below. |
| `SDL_DMEDIA` | `ON` | Sound through the IRIX Audio Library. |

SDL_net and SDL_mixer are built with the same toolchain file, and with `-DSDL3_DIR=` naming the build directory of SDL.

On the SGI, `LD_LIBRARYN32_PATH` tells programs where `libSDL3.so.0` is.

## What works

- **Video:** X11, with OpenGL through GLX. There is no Vulkan and no OpenGL ES.
- **Sound:** playback only, no recording. The driver is called `dmedia`.
- **Not there:** joysticks and game controllers, haptic devices, cameras, sensors.

## Display modes

The X server of IRIX has no XRandR, but the video hardware can change its format (what `xsetmon` does). SDL offers the formats that are not larger than the X screen as fullscreen modes. Changing the format does not change the size of the X screen: a smaller format shows a part of it. SDL loads the old format again when it leaves fullscreen mode.

The hint or environment variable `SDL_VIDEO_X11_SGIVC` changes this:

| Value | Meaning |
|---|---|
| `1` (default) | Formats that the monitor accepts |
| `0` | Only the mode of the desktop |
| `all` | All formats, also those the X server does not know the monitor to accept |

**Be careful with `all`:** the monitor may not be able to show such a format.

## Pseudo-SIMD

The processors of these machines have 64-bit registers, but no SIMD instructions for pixels. With `SDL_PSEUDO_SIMD`, SDL calculates four channels, or eight bytes, side by side in one register. The operations come from [mips-pseudo-simd](https://github.com/kulichbulich/mips-pseudo-simd). SDL uses its header only, so there is nothing to link or to install.

These have such a loop:

- copies between the 32-bit formats, and blits with an alpha channel, one alpha for the surface, or a color and alpha modulation
- 8-bit surfaces with a color key
- linear scaling
- filled rectangles with blending in the software renderer
- triangles of the software renderer between the 32-bit formats, with a texture, one color or a color for each corner: copied, blended or added
- YV12, IYUV, NV12 and NV21 to the 32-bit formats
- mixing 16-bit sound at full volume, and changing its byte order
- mixing float sound, and converting it to 16 bits

On an O2 with an R5000 at 200 MHz most of them are 1.5 to 4 times as fast as the C code, and triangles 3 to 17 times as fast as SDL without the changes for IRIX. The numbers are processor cycles per pixel, **C code / pseudo-SIMD**. Those of the R5000 were measured, with SDL built for MIPS III and the triangles for MIPS IV; those of the R10000 were calculated with a simulator for whole programs.

| Operation | R5000, measured | R10000, calculated |
|---|---:|---:|
| Blit XRGB8888 to XBGR8888 | 24 / **15** | 7.2 / **3.7 to 4.3** |
| Blend ARGB8888 on XBGR8888 | 74 / **30** | 30.8 / **12.4** |
| ... with a color and alpha modulation | 138 / **79** | |
| Blend with a surface alpha of 100 | 55 / **30** | 24.1 / **14.1** |
| Additive blending | 72 / **34** | 30.8 / **16.1** |
| Blit with a color key, 8 bits | 8.4 / **2.9** | |
| Linear scaling to twice the size | 192 / **46** | 144.5 / **23.9** |
| Filled rectangle with blending | 83 / **22** | 58.2 / **10.2** |
| IYUV to XBGR8888 | 50 / **28** | 22.1 / **13.2** |
| Textured triangle, copied | 216 / **21** | 151 (24) / **9** |
| ... blended | 585 / **52** | 343 (198) / **27** |
| ... blended, with a color for each corner | 973 / **116** | 685 (310) / **68** |
| Triangle with a color for each corner | 413 / **25** | 315 (76) / **15** |
| Mixing 16-bit sound at full volume, per sample | 26 / **6.4** | |

The surfaces are 320x240 and do not fit into the first-level cache, so a part of each time is the memory. A plain copy without a conversion takes 11 to 14 cycles a pixel on this O2, with or without pseudo-SIMD.

The triangles have about 5800 pixels. The first number is that of SDL without the changes for IRIX, the one in brackets that of the C code now: it adds up quotients and remainders instead of dividing for every pixel, and does not look at the pixels beside the triangle. Small triangles gain less, because each one has to be prepared: with 26 pixels, a blended one went from 677 to 213 cycles a pixel on the R5000, and from about 430 to 126 on the R10000 (calculated).

Sound gains less, apart from full volume. On the R5000 changing the byte order is 1.5 times as fast, converting float to 16 bits 1.4 times, and mixing float sound 1.1 times. Mixing 16-bit sound with a volume and converting it to float take as long as with the C code.

The colors and the alpha are the same as those of the C code, with two exceptions. The unused byte of a format without alpha is written as 0xFF or left alone, as the SSE and NEON code does it. And for YUV values that lie far outside the RGB colors, the C code can give a wrong color (Y 16, U 64, V 64 in BT.601: blue 255 instead of 0). The new loop limits them correctly, as the SSE code does.

## Sound conversion

If the two sample rates have a simple ratio, SDL calculates the coefficients of the resampler once for each call and uses them again and again. This is the case from 11025 or 22050 to 44100 Hz and from 8000, 16000, 24000 or 32000 to 48000 Hz, but not between 44100 and 48000 Hz. The samples are the same to the last bit. On an O2 with an R5000, converting 16-bit stereo sound from 22050 to 44100 Hz with an `SDL_AudioStream` takes 60 % of the time it took before (measured: 90 cycles for a sample became 54). For the resampler alone the simulators say 50 to 60 % on the R10000 and 40 to 50 % on the R5000.

## Known problems

- The software renderer draws textured triangles (`SDL_RenderGeometry()`, `SDL_RenderTextureAffine()`) slowly if the texture or the window does not have a 32-bit format, or with the blend modes `SDL_BLENDMODE_MOD` and `SDL_BLENDMODE_MUL`: a blended pixel takes about 200 cycles on the R10000 model. Rectangles and `SDL_RenderTextureRotated()` do not use this code.
