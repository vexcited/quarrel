#ifndef QUARREL_VOICE_PICTURE_H
#define QUARREL_VOICE_PICTURE_H

#include <civue/gfx.h>

#include "voice/frame.h"

/* ========================================================================== */
/* frames as a texture to draw: what someone's camera or screen shows right   */
/* now. frames come from any thread, the texture is the main thread's.        */
/* ========================================================================== */

typedef struct Picture Picture;

// what every picture draws with, and what runs on the main thread when one
// of them has a new frame to show. called once, before any picture is made.
void pictures_start(civue_gfx *gfx, void (*changed)(void));

// main thread. null when pictures_start was not called.
Picture *picture_new(void);
// main thread, null is fine. picture_show may not be running, nor run
// after.
void picture_free(Picture *p);

// keeps the frame to be shown, in place of the one before when the main
// thread did not take that one yet. any thread, one at a time for a
// picture.
void picture_show(Picture *p, const VideoFrame *f);
// shows nothing anymore, until the next frame. main thread.
void picture_clear(Picture *p);

// the texture of the last frame and its size in pixels, 0 before the first
// one. main thread, the texture stays valid until the frame being drawn is
// done.
civue_texture picture_texture(Picture *p, uint32_t *width, uint32_t *height);

#endif
