#ifndef QUARREL_VOICE_SCREEN_H
#define QUARREL_VOICE_SCREEN_H

#include "voice/frame.h"

/* ========================================================================== */
/* a screen or a window, shared: its pictures and what it plays. what is      */
/* shared is the user's choice. where the system lets an app see what there   */
/* is, macOS once allowed to record the screen, they make it in Quarrel from  */
/* what screen_look lists. everywhere they may make it in the system's own    */
/* picker: ScreenCaptureKit's on macOS, the desktop portal's on Linux and     */
/* Windows.Graphics.Capture's on Windows. one share at a time. called from    */
/* the main thread.                                                           */
/* ========================================================================== */

// something that can be shared.
typedef struct {
  // what the system knows it by, among the windows or among the screens.
  uint64_t id;
  // a window rather than a whole screen.
  bool window;
  // a window's title or a screen's name, and the application a window is
  // of.
  char name[128], app[64];
} ScreenSource;

typedef struct {
  void *ctx;
  // what can be shared right now, the screens first. not `allowed`: the
  // system keeps it from Quarrel until the user lets it record the screen,
  // and nothing is listed. main thread, at every look.
  void (*listed)(void *ctx, const ScreenSource *sources, size_t count,
                 bool allowed);
  // what one of them shows right now, small. main thread.
  void (*preview)(void *ctx, const ScreenSource *source, const VideoFrame *f);
} ScreenLooks;

// whether Quarrel can list what there is to share. where it cannot, the
// system's picker is the only way to choose.
bool screen_lists(void);
// looks at what can be shared, again every moment until screen_unlook. the
// first look asks the user to let Quarrel record the screen, when the
// system wants that.
void screen_look(const ScreenLooks *l);
// no callback runs once it returned.
void screen_unlook(void);
// opens where the user lets Quarrel record the screen.
void screen_allow(void);

typedef struct {
  // the most pictures a second, and the size they fit in: a larger screen
  // is scaled down where the system does it for free, or else left to the
  // encoder.
  uint32_t fps, most_wide, most_tall;
  // what it plays is shared too.
  bool sound;
  // what is shared, as screen_look listed it. not `chosen`: the system's
  // picker asks.
  bool chosen;
  ScreenSource source;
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

// shares what was chosen, or opens the system's picker. `picked` then says
// how it went. false when a share is under way or the system has no way to
// share.
bool screen_share(const ScreenOptions *o, const ScreenEvents *e);
// whether a share under way can go on another way: screen_adjust.
bool screen_adjusts(void);
// how the share under way goes on from now: its pace, the size it fits in
// and whether what it plays is shared. what is shared stays.
void screen_adjust(const ScreenOptions *o);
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
