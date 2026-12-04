#ifndef QUARREL_VOICE_VIDEO_H
#define QUARREL_VOICE_VIDEO_H

#include "discord/util.h"
#include "voice/frame.h"
#include "voice/picture.h"
#include "voice/rtp.h"

/* ========================================================================== */
/* the pictures of a call: a camera or a screen on its way out, encoded, cut  */
/* into packets and sent again when they are lost, and what the others send   */
/* on its way in, put back in order, asked for again, decoded and drawn.      */
/* voice.c owns the socket and the keys and lends them through a link.        */
/* ========================================================================== */

typedef struct {
  void *ctx;
  // seals a picture from one end of the call to the other, 0 while the
  // call's keys are not there. any thread.
  size_t (*sealed_size)(void *ctx, size_t len);
  size_t (*seal)(void *ctx, uint32_t ssrc, const uint8_t *frame, size_t len,
                 uint8_t *out, size_t cap);
  // opens one `user_id` sealed, 0 when it cannot be.
  size_t (*open)(void *ctx, Snowflake user_id, const uint8_t *frame,
                 size_t len, uint8_t *out, size_t cap);
  // sends a packet of video, and one of rtcp, to the server. any thread.
  void (*send)(void *ctx, const RtpHeader *h, const uint8_t *payload,
               size_t len);
  void (*send_rtcp)(void *ctx, const uint8_t *packet, size_t len);
} VideoLink;

/* ========================================================================== */
/* out.                                                                       */
/* ========================================================================== */

typedef struct {
  // the size pictures fit in, how many go out a second at most, and the
  // bits a second they may take.
  uint32_t most_wide, most_tall, fps, bitrate;
  // a screen rather than a camera.
  bool screen;
} VideoSending;

// the bits a second pictures of this size at this pace are given.
uint32_t video_bitrate(uint32_t width, uint32_t height, uint32_t fps);

typedef struct VideoOut VideoOut;

// `ssrc` and `rtx_ssrc` are what the server gave to send with.
VideoOut *video_out_new(const VideoLink *link, uint32_t ssrc,
                        uint32_t rtx_ssrc, const VideoSending *how);
// waits for the pictures being encoded: nothing is sent once it returned.
void video_out_free(VideoOut *o);

// a frame to send, from one thread at a time. dropped when it comes sooner
// than the pace allows or while nobody watches.
void video_out_frame(VideoOut *o, const VideoFrame *f);
// the next picture is one that needs none before it. any thread.
void video_out_keyframe(VideoOut *o);
// nobody watches: nothing is encoded until someone does. any thread.
void video_out_pause(VideoOut *o, bool paused);
// what the server says of how the packets fare: which to send again, that
// a keyframe is needed, how many are lost, which the bitrate follows, and
// whether anyone watches.
// `packet` is opened rtcp, one thread at a time.
void video_out_rtcp(VideoOut *o, const uint8_t *packet, size_t len);
// tells the server how much was sent, now and then. the thread of
// video_out_rtcp.
void video_out_tick(VideoOut *o, double now);
// the size pictures go out at, 0 before the first.
void video_out_size(const VideoOut *o, uint32_t *width, uint32_t *height);

/* ========================================================================== */
/* in.                                                                        */
/* ========================================================================== */

typedef struct VideoIn VideoIn;

// the pictures `user_id` sends with `ssrc`, the packets sent again coming
// with `rtx_ssrc`. `self_ssrc` is what the account's own reports are
// signed with. main thread.
VideoIn *video_in_new(const VideoLink *link, uint32_t self_ssrc,
                      Snowflake user_id, uint32_t ssrc, uint32_t rtx_ssrc);
// main thread. the two below may not be running, nor run after.
void video_in_free(VideoIn *in);

// an opened packet of `ssrc` or of `rtx_ssrc`. one thread at a time.
void video_in_packet(VideoIn *in, const RtpHeader *h, const uint8_t *payload,
                     size_t len, double now);
// asks again for what is missing, and for a keyframe when pictures were
// lost. the same thread, every few milliseconds.
void video_in_tick(VideoIn *in, double now);

[[gnu::pure]] Snowflake video_in_user(const VideoIn *in);
[[gnu::pure]] uint32_t video_in_ssrc(const VideoIn *in);
[[gnu::pure]] uint32_t video_in_rtx_ssrc(const VideoIn *in);
// what it shows, which is nothing until a keyframe came. main thread.
Picture *video_in_picture(VideoIn *in);

#endif
