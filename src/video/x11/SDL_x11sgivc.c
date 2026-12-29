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

#if defined(SDL_VIDEO_DRIVER_X11) && defined(SDL_VIDEO_DRIVER_X11_SGIVC)

/* Display modes on IRIX, through the SGI-VIDEO-CONTROL extension (the one that
   xsetmon uses). IRIX has no XRandR, so without this the desktop is the only
   mode SDL knows, and its refresh rate is 0.

   The idea of using XSGIvc in SDL's X11 driver, and the choice of calls, come
   from technomancer's SDL2-irix branch (github.com/techomancer/SDL, commit
   6972ad003, zlib license like the rest of SDL). This is a separate
   implementation.

   Loading a video format changes the timing only. The X screen keeps its size,
   a smaller format shows a part of it, and a fullscreen window has to be in
   that part. */

#include "SDL_x11video.h"
#include "SDL_x11sgivc.h"

static int sgivc_xerror;

static int X11_SGIvcCatchError(Display *display, XErrorEvent *e)
{
    sgivc_xerror = e->error_code;
    return 0;
}

static bool CheckSGIvc(Display *display)
{
    int major = 0, minor = 0;

    if (!SDL_GetHintBoolean(SDL_HINT_VIDEO_X11_SGIVC, true)) {
        return false;
    }
    if (!SDL_X11_HAVE_SGIVC || !X11_XSGIvcQueryVersion(display, &major, &minor)) {
        return false;
    }
    // Loading a format by name came with version 1.1
    return major > 1 || (major == 1 && minor >= 1);
}

// Find the video channel that shows this screen, and the format it uses now.
void X11_InitSGIvc(Display *display, SDL_DisplayData *data, SDL_DisplayMode *mode)
{
    XSGIvcScreenInfo screeninfo;
    int channel;

    if (!CheckSGIvc(display)) {
        return;
    }

    SDL_zero(screeninfo);
    if (!X11_XSGIvcQueryVideoScreenInfo(display, data->screen, &screeninfo)) {
        return;
    }

    for (channel = 0; channel < screeninfo.numChannels && !data->use_sgivc; ++channel) {
        XSGIvcChannelInfo *info = NULL;

        if (!X11_XSGIvcQueryChannelInfo(display, data->screen, channel, &info) || !info) {
            continue;
        }
        if (info->active && info->vfinfo.name[0]) {
            data->use_sgivc = true;
            data->sgivc_channel = channel;
            data->sgivc_newport = (SDL_strcasecmp(screeninfo.graphicsType, "ng1") == 0);
            SDL_strlcpy(data->sgivc_original, info->vfinfo.name, sizeof(data->sgivc_original));
            SDL_strlcpy(data->sgivc_current, info->vfinfo.name, sizeof(data->sgivc_current));
            SDL_strlcpy(mode->internal->sgivc_format, info->vfinfo.name, sizeof(mode->internal->sgivc_format));
            mode->refresh_rate = info->vfinfo.verticalRetraceRate;
        }
        X11_XFree(info);
    }
}

void X11_AddSGIvcModes(Display *display, SDL_VideoDisplay *sdl_display)
{
    SDL_DisplayData *data = sdl_display->internal;
    const char *hint = SDL_GetHint(SDL_HINT_VIDEO_X11_SGIVC);
    const Bool match_monitor = (hint && SDL_strcasecmp(hint, "all") == 0) ? False : True;
    XSGIvcVideoFormatInfo pattern, *formats;
    int i, count = 0;

    if (!data->use_sgivc) {
        return;
    }

    /* A query mask of 0 selects every format, match_monitor those that the
       monitor accepts. A server that does not know its monitor returns none
       then, and SDL must not guess here. */
    SDL_zero(pattern);
    formats = X11_XSGIvcListVideoFormats(display, data->screen, data->sgivc_channel, &pattern, 0, match_monitor, 1000, &count);
    if (!formats) {
        return;
    }

    for (i = 0; i < count; ++i) {
        const XSGIvcVideoFormatInfo *f = &formats[i];
        SDL_DisplayModeData *modedata;
        SDL_DisplayMode mode;

        /* No stereo, no interlace, nothing larger than the X screen. The rate
           tells the interlaced formats: Newport's NTSC and PAL ones claim a
           single field, but at 30 and 25 Hz. */
        if (f->formatFlags != 0 || f->fieldCount > 1 || f->verticalRetraceRate < 45.0f ||
            f->width > DisplayWidth(display, data->screen) ||
            f->height > DisplayHeight(display, data->screen)) {
            continue;
        }

        modedata = (SDL_DisplayModeData *)SDL_calloc(1, sizeof(*modedata));
        if (!modedata) {
            break;
        }
        SDL_strlcpy(modedata->sgivc_format, f->name, sizeof(modedata->sgivc_format));

        SDL_zero(mode);
        mode.format = sdl_display->desktop_mode.format;
        mode.w = f->width;
        mode.h = f->height;
        mode.refresh_rate = f->verticalRetraceRate;
        mode.internal = modedata;
        if (!SDL_AddFullscreenDisplayMode(sdl_display, &mode)) {
            SDL_free(modedata);
        }
    }
    X11_XSGIvcFreeVideoFormatInfo(formats);
}

bool X11_LoadSGIvcFormat(Display *display, SDL_DisplayData *data, const char *name)
{
    int (*handler)(Display *, XErrorEvent *);
    XSGIvcChannelInfo *info = NULL;
    Status status;

    if (SDL_strcmp(name, data->sgivc_current) == 0) {
        return true;
    }

    /* Xlib's default error handler would end the program and leave the monitor
       with whatever the failed request has set. */
    X11_XSync(display, False);
    sgivc_xerror = 0;
    handler = X11_XSetErrorHandler(X11_SGIvcCatchError);
    status = X11_XSGIvcLoadVideoFormatByName(display, data->screen, data->sgivc_channel, name);
    X11_XSync(display, False);
    X11_XSetErrorHandler(handler);

    if (!status || sgivc_xerror) {
        return SDL_SetError("XSGIvc could not load video format '%s'", name);
    }
    SDL_strlcpy(data->sgivc_current, name, sizeof(data->sgivc_current));

    /* Which part of the X screen is visible now? Not always the top left.

       Newport shows the last lines of its frame buffer: for a format of 768
       lines on a screen of 1024 the X server sets the TOPSCAN register to 255,
       so the picture starts at line 256. The source rectangle of the channel
       does not say so, it stays 0,0 1280x1024. For other graphics, use the
       rectangle if it has the size of the new format, else 0,0. */
    data->x = data->y = 0;
    if (X11_XSGIvcQueryChannelInfo(display, data->screen, data->sgivc_channel, &info) && info) {
        const int w = info->vfinfo.width, h = info->vfinfo.height;

        if (data->sgivc_newport) {
            data->y = SDL_max(DisplayHeight(display, data->screen) - h, 0);
        } else if ((int)info->source.width == w && (int)info->source.height == h) {
            data->x = (int)info->source.x;
            data->y = (int)info->source.y;
        }
        SDL_LogDebug(SDL_LOG_CATEGORY_VIDEO, "x11: video format '%s' %dx%d, source %d,%d %dx%d -> fullscreen at %d,%d",
                     name, w, h, (int)info->source.x, (int)info->source.y,
                     (int)info->source.width, (int)info->source.height, data->x, data->y);
        X11_XFree(info);
    }
    return true;
}

#endif // SDL_VIDEO_DRIVER_X11 && SDL_VIDEO_DRIVER_X11_SGIVC
