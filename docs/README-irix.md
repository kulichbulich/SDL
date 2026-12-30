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

- **Video:** X11, with OpenGL through GLX. There is no Vulkan and no OpenGL ES. `SDL_Renderer` draws in software if the program does not ask for OpenGL, see below.
- **Sound:** playback only, no recording. The driver is called `dmedia`.
- **Mouse:** relative mode too. The X server of IRIX has no XInput2, so SDL calculates the motion from the positions of the pointer and moves the pointer back to the middle of the window before it reaches an edge.
- **Not there:** joysticks and game controllers, haptic devices, cameras, sensors.

## Colors

The desktop of IRIX has 8 bits a pixel by default. SDL gives a window 24 bits even there, if the graphics have them, so a program does not have to do anything for full color.

A program that draws with 256 colors is faster with an 8-bit window: the X server copies a quarter of the data, and changing the palette costs nothing. It has to ask for that with the hint or environment variable `SDL_VIDEO_X11_PALETTED`, set to `1` before it initializes the video subsystem. Its windows then have the format `SDL_PIXELFORMAT_INDEX8`. It draws into the surface from `SDL_GetWindowSurface()`, and the palette of this surface is the one on the screen.

`SDL_Renderer` should not be used with such a window. For blending, SDL looks for the nearest color in the palette for each pixel: a small scene with blended textures took 2.8 seconds a frame on an O2 with an R5000, and 21 ms in a 24-bit window.

`SDL_VIDEO_X11_VISUALID` chooses one visual by its number, as on every X11 system. `xdpyinfo` lists them.

## Display modes

The X server of IRIX has no XRandR, but the video hardware can change its format (what `xsetmon` does). SDL offers the formats that are not larger than the X screen as fullscreen modes. Changing the format does not change the size of the X screen: a smaller format shows a part of it. SDL loads the old format again when it leaves fullscreen mode.

The hint or environment variable `SDL_VIDEO_X11_SGIVC` changes this:

| Value | Meaning |
|---|---|
| `1` (default) | Formats that the monitor accepts |
| `0` | Only the mode of the desktop |
| `all` | All formats, also those the X server does not know the monitor to accept |

**Be careful with `all`:** the monitor may not be able to show such a format.

## OpenGL

`SDL_CreateRenderer()` without a name takes the software renderer. The OpenGL renderer has to be asked for, by its name `opengl` or with the environment variable `SDL_RENDER_DRIVER=opengl`, because it cannot do everything on IRIX:

- There is no `GL_EXT_framebuffer_object`, so there are no textures with `SDL_TEXTUREACCESS_TARGET`. A program that draws to textures needs the software renderer.
- There are no shaders, so SDL converts YUV and 8-bit textures itself.
- Custom blend modes cannot multiply a color by itself (`SRC_COLOR` as the source factor, `DST_COLOR` as the destination factor).

SDL asks for 8 bits of red, green, blue and alpha if the program does not set the sizes. If there is no such visual, SDL takes one without alpha, or the one with the most bits of color. With two buffers, an O2 has 5 bits of each color and Newport graphics (Indy) have 4. `SDL_GL_GetAttribute()` tells what the program got.

On an O2 the OpenGL renderer waits for the retrace, so a frame takes at least 16.7 ms at 60 Hz. It is worth it for large windows: a game with 320x200 pixels, scaled to 640x400, takes 17 ms a frame with OpenGL and 41 ms in software, scaled to 1280x1000 it takes 33 and 175 ms (R5000, 200 MHz). In an emulated Indy, which has no hardware for textures, the software renderer is about 5 times as fast as OpenGL.

**Call `glFinish()` before `glDeleteTextures()` in your own OpenGL code.** If a program frees a texture while the graphics of an O2 are still drawing, the kernel of IRIX 6.5.22 can panic (`KERNEL FAULT` in `crmFifoWait()`), and the machine stops. The same may happen when `glTexImage2D()` gives a texture another size. SDL does this for its own textures, and before it destroys a context or makes none current. So `SDL_DestroyTexture()` waits until everything is drawn: do not call it in every frame, use textures again.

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

On an O2 with an R5000 at 200 MHz most of them are 1.5 to 4 times as fast as the C code, and triangles 3 to 17 times as fast as SDL without the changes for IRIX. On an O2 with an R10000 at 195 MHz it is 1.5 to 5 times and 3 to 22 times. The numbers are processor cycles per pixel, **C code / pseudo-SIMD**, measured with SDL built for MIPS III and the triangles for MIPS IV.

| Operation | R5000 | R10000 |
|---|---:|---:|
| Blit XRGB8888 to XBGR8888 | 24 / **15** | 8.8 / **5.2** |
| Blend ARGB8888 on XBGR8888 | 74 / **30** | 37 / **13** |
| ... with a color and alpha modulation | 138 / **79** | 87 / **59** |
| Blend with a surface alpha of 100 | 55 / **30** | 27 / **16** |
| Additive blending | 72 / **34** | 37 / **17** |
| Blit with a color key, 8 bits | 8.4 / **2.9** | 6.7 / **1.6** |
| Linear scaling to twice the size | 192 / **46** | 156 / **30** |
| Filled rectangle with blending | 83 / **22** | 60 / **12** |
| IYUV to XBGR8888 | 50 / **28** | 24 / **14** |
| Textured triangle, copied | 216 / **21** | 154 / **8.8** |
| ... blended | 585 / **52** | 355 / **26** |
| ... blended, with a color for each corner | 973 / **116** | 715 / **63** |
| Triangle with a color for each corner | 413 / **25** | 321 / **14** |
| Mixing 16-bit sound at full volume, per sample | 26 / **6.4** | 12.2 / **3.3** |

The surfaces are 320x240 and do not fit into the first-level cache, so a part of each time is the memory. A plain copy without a conversion takes 11 to 14 cycles a pixel on the R5000 and 3 on the R10000, with or without pseudo-SIMD.

The triangles have about 5800 pixels. The first number is that of SDL without the changes for IRIX. The C code now is faster than that too: it adds up quotients and remainders instead of dividing for every pixel, and does not look at the pixels beside the triangle. Small triangles gain less, because each one has to be prepared: with 26 pixels, a blended one went from 677 to 213 cycles a pixel on the R5000, and from 434 to 133 on the R10000.

Sound gains less, apart from full volume. On the R5000 changing the byte order is 1.5 times as fast, converting float to 16 bits 1.4 times, and mixing float sound 1.1 times. Mixing 16-bit sound with a volume and converting it to float take as long as with the C code. On the R10000 only changing the byte order gains, 1.3 times. Mixing float sound takes 1.1 to 1.2 times as long as with the C code there, and mixing 16-bit sound with a volume 1.05 times.

The colors and the alpha are the same as those of the C code, with two exceptions. The unused byte of a format without alpha is written as 0xFF or left alone, as the SSE and NEON code does it. And for YUV values that lie far outside the RGB colors, the C code can give a wrong color (Y 16, U 64, V 64 in BT.601: blue 255 instead of 0). The new loop limits them correctly, as the SSE code does.

## Sound conversion

If the two sample rates have a simple ratio, SDL calculates the coefficients of the resampler once for each call and uses them again and again. This is the case from 11025 or 22050 to 44100 Hz and from 8000, 16000, 24000 or 32000 to 48000 Hz, but not between 44100 and 48000 Hz. The samples are the same to the last bit. On an O2 with an R5000, converting 16-bit stereo sound from 22050 to 44100 Hz with an `SDL_AudioStream` takes 60 % of the time it took before (90 cycles for a sample became 54), and 64 % on an R10000 (52 became 33).

## Known problems

- **For an R10000, SDL needs a GCC that has `36-irix-mult-div-placement.diff` of SGI_Toolchain.** Without it a program gets a wrong result now and then, for example a wrong pixel in a triangle with a repeated texture (`SDL_TEXTURE_ADDRESS_WRAP`). IRIX continues the program at a wrong place after an interrupt if the compiler has put a multiplication into the delay slot of a branch. The other processors do not have the problem. With an older GCC, compile with `-fno-delayed-branch`.
- The software renderer draws textured triangles (`SDL_RenderGeometry()`, `SDL_RenderTextureAffine()`) slowly if the texture or the window does not have a 32-bit format, or with the blend modes `SDL_BLENDMODE_MOD` and `SDL_BLENDMODE_MUL`: a blended pixel takes about 200 cycles on the R10000 model. Rectangles and `SDL_RenderTextureRotated()` do not use this code.
