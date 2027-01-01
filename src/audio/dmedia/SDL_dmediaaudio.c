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

#ifdef SDL_AUDIO_DRIVER_DMEDIA

// Driver for the Audio Library (libaudio) of IRIX 6.5. Playback only.
// It comes from the IRIX port of SDL 2 by Axatax (github.com/kulichbulich/sdl2-irix).

#include <errno.h>

#include "../SDL_audiodev_c.h"
#include "SDL_dmediaaudio.h"

/* The least that the queue of the port holds, in milliseconds. Two buffers are
   46 ms with the default sizes. That is not enough on a slow machine: timers run
   out up to two ticks of 10 ms late, and the thread waits for the processor when
   the program or the X server draws. */
#define DMEDIA_QUEUE_MS 80

static bool DMEDIA_WaitDevice(SDL_AudioDevice *device)
{
    while (!SDL_GetAtomicInt(&device->shutdown)) {
        const int missing = device->sample_frames - alGetFillable(device->hidden->audio_port);
        if (missing <= 0) {
            break; // ready to go!
        }
        SDL_Delay((Uint32)((missing * 1000) / device->spec.freq) + 1);
    }
    return true;
}

static bool DMEDIA_PlayDevice(SDL_AudioDevice *device, const Uint8 *buffer, int buflen)
{
    const int frames = buflen / SDL_AUDIO_FRAMESIZE(device->spec);
    return (alWriteFrames(device->hidden->audio_port, (void *)buffer, frames) >= 0);
}

static Uint8 *DMEDIA_GetDeviceBuf(SDL_AudioDevice *device, int *buffer_size)
{
    return device->hidden->mixbuf;
}

static void DMEDIA_CloseDevice(SDL_AudioDevice *device)
{
    if (device->hidden) {
        if (device->hidden->audio_port) {
            // alClosePort() drops what is still in the queue, and SDL has waited for two buffers only
            const int filled = alGetFilled(device->hidden->audio_port);
            if ((filled > 0) && !SDL_GetAtomicInt(&device->zombie)) {
                SDL_Delay((Uint32)((filled * 1000) / device->spec.freq) + 1);
            }
            alClosePort(device->hidden->audio_port);
        }
        SDL_free(device->hidden->mixbuf);
        SDL_free(device->hidden);
        device->hidden = NULL;
    }
}

static bool DMEDIA_SetRate(SDL_AudioDevice *device)
{
    ALpv param;

    SDL_zero(param);
    param.param = AL_RATE;
    param.value.ll = alIntToFixed(device->spec.freq); // 32.32 fixed point

    /* This is where a machine without audio hardware (an O2 without its AV card)
       fails. It has to be an error: going on without a port crashes the audio
       thread in alWriteFrames(). */
    if (alSetParams(AL_DEFAULT_OUTPUT, &param, 1) < 0) {
        return SDL_SetError("Couldn't set the audio output rate: %s", alGetErrorString(oserror()));
    }

    // The hardware takes the nearest rate it has. SDL resamples if it knows about that.
    SDL_zero(param);
    param.param = AL_RATE;
    if (alGetParams(AL_DEFAULT_OUTPUT, &param, 1) >= 0 && param.sizeOut >= 0) {
        const int freq = (int)((param.value.ll + 0x80000000LL) >> 32);
        if (freq > 0) {
            device->spec.freq = freq;
        }
    }
    return true;
}

static int DMEDIA_QueueSize(SDL_AudioDevice *device)
{
    const char *hint = SDL_GetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES);
    int buffers = 2;

    // Somebody who chooses the size of the buffer chooses the latency too, and gets just two of them.
    if (!hint || (SDL_atoi(hint) <= 0)) {
        while ((buffers * device->sample_frames * 1000) / device->spec.freq < DMEDIA_QUEUE_MS) {
            buffers++;
        }
    }
    return buffers * device->sample_frames;
}

static ALport DMEDIA_OpenPort(SDL_AudioDevice *device, int width)
{
    ALport port = NULL;
    ALconfig config = alNewConfig();
    if (config) {
        if ((alSetSampFmt(config, AL_SAMPFMT_TWOSCOMP) >= 0) &&
            (alSetWidth(config, width) >= 0) &&
            (alSetQueueSize(config, DMEDIA_QueueSize(device)) >= 0) &&
            (alSetChannels(config, device->spec.channels) >= 0)) {
            port = alOpenPort("SDL audio", "w", config);
        }
        alFreeConfig(config);
    }
    return port;
}

static bool DMEDIA_OpenDevice(SDL_AudioDevice *device)
{
    // Initialize all variables that we clean on shutdown
    device->hidden = (struct SDL_PrivateAudioData *)SDL_calloc(1, sizeof(*device->hidden));
    if (!device->hidden) {
        return false;
    }

    if (!DMEDIA_SetRate(device)) {
        return false;
    }

    SDL_AudioFormat test_format;
    const SDL_AudioFormat *closefmts = SDL_ClosestAudioFormats(device->spec.format);
    while (!device->hidden->audio_port && (test_format = *(closefmts++)) != 0) {
        int width;
        switch (test_format) {
        case SDL_AUDIO_S8:
            width = AL_SAMPLE_8;
            break;
        case SDL_AUDIO_S16BE:
            width = AL_SAMPLE_16;
            break;
        default:
            continue;
        }

        device->spec.format = test_format;
        device->hidden->audio_port = DMEDIA_OpenPort(device, width);
        if (!device->hidden->audio_port && device->spec.channels > 2) {
            device->spec.channels = 2; // can't handle > stereo?
            device->hidden->audio_port = DMEDIA_OpenPort(device, width);
        }
    }

    if (!device->hidden->audio_port) {
        return SDL_SetError("Couldn't open an audio port: %s", alGetErrorString(oserror()));
    }

    SDL_UpdatedAudioDeviceFormat(device);

    device->hidden->mixbuf = (Uint8 *)SDL_malloc(device->buffer_size);
    if (!device->hidden->mixbuf) {
        return false;
    }
    SDL_memset(device->hidden->mixbuf, device->silence_value, device->buffer_size);

    return true; // We're ready to rock and roll. :-)
}

static bool DMEDIA_Init(SDL_AudioDriverImpl *impl)
{
    // Errors come back as return values; by default the library also prints them
    alSetErrorHandler(AL_NO_ERRORS);

    impl->OpenDevice = DMEDIA_OpenDevice;
    impl->WaitDevice = DMEDIA_WaitDevice;
    impl->PlayDevice = DMEDIA_PlayDevice;
    impl->GetDeviceBuf = DMEDIA_GetDeviceBuf;
    impl->CloseDevice = DMEDIA_CloseDevice;
    impl->OnlyHasDefaultPlaybackDevice = true;
    return true;
}

AudioBootStrap DMEDIA_bootstrap = {
    "dmedia", "IRIX digital media audio", DMEDIA_Init, false, false
};

#endif // SDL_AUDIO_DRIVER_DMEDIA
