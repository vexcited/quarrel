#ifndef QUARREL_VOICE_SCREEN_H
#define QUARREL_VOICE_SCREEN_H

#include "voice/frame.h"

/* ========================================================================== */
/* a screen or a window, shared: its pictures and what it plays. what is      */
/* shared is the user's choice, made in the system's own picker, which no     */
/* app may make for them: ScreenCaptureKit's on macOS, the desktop portal's   */
/* on Linux and Windows.Graphics.Capture's on Windows. one share at a time.   */
/* called from the main thread.                                               */
/* ========================================================================== */

typedef struct {
  // the most pictures a second, and the size they fit in: a larger screen
  // is scaled down where the system does it for free, or else left to the
  // encoder.
  uint32_t fps, most_wide, most_tall;
  // what it plays is shared too.
  bool sound;
} ScreenOptions;

typedef struct {
  void *ctx;
  // the user picked, the share starts, or `shared` is false: they closed
  // the picker, the system refused or the capture could not start, and the
  // share is over. main thread, once.
  void (*picked)(void *ctx, bool shared);
  // a picture of what is shared, on a thread of the capture's. while
  // nothing moves the last one comes again, twice a second at least, so
  // that a keyframe asked for never waits long.
  void (*frame)(void *ctx, const VideoFrame *f);
  // what was played since the last call, as interleaved stereo floats at
  // 48 kHz, without what Quarrel itself plays: the call is not sent back to
  // who is in it. on an audio thread, where nothing may block. never runs
  // when the system cannot.
  void (*sound)(void *ctx, const float *samples, size_t frames);
  // the share is over without screen_stop: the window closed, or the user
  // stopped it from the system's own controls. main thread, once.
  void (*ended)(void *ctx);
} ScreenEvents;

// opens the system's picker, `picked` then says how it went. false when a
// share is under way or the system has no way to share.
bool screen_share(const ScreenOptions *o, const ScreenEvents *e);
// ends the share, or closes the picker. no callback runs once it returned.
void screen_stop(void);
// from screen_share until screen_stop, `ended` or a `picked` that says no.
bool screen_sharing(void);
// what is shared as the system names it, like a window's title, empty when
// it gives none. valid until the share is over.
const char *screen_name(void);
// whether this system can share what a screen plays.
bool screen_has_sound(void);

#endif
