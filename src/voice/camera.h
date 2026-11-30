#ifndef QUARREL_VOICE_CAMERA_H
#define QUARREL_VOICE_CAMERA_H

#include <stdint.h>

#include <civue/gfx.h>

#include "voice/frame.h"

/* ========================================================================== */
/* what a camera sees, as a texture to draw, mirrored as its owner expects    */
/* to see themselves. main thread.                                            */
/* ========================================================================== */

// asks for the camera when it was never asked, then films with the one of
// this id, the system's own for a null one or one that is gone. `changed`
// runs on the main thread once it started or could not, and at every picture.
void camera_start(civue_gfx *gfx, const char *id, void (*changed)(void));
void camera_stop(void);
bool camera_running(void);
// the camera may not be used, as the last start found.
bool camera_denied(void);
// films with the camera of this id when it is not the one filming.
void camera_follow(const char *id);
// the last picture and its size in pixels, 0 before the first one.
civue_texture camera_picture(uint32_t *width, uint32_t *height);

// `frame` runs with every picture filmed while the camera runs, on a thread
// of the camera's, for a call to send them: none is dropped for the window
// being slow to draw. it stays over stops and starts, until another is
// given. a null one ends it, and no call of the one before runs once this
// returned.
void camera_tap(void (*frame)(void *ctx, const VideoFrame *f), void *ctx);

#endif
