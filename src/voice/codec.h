#ifndef QUARREL_VOICE_CODEC_H
#define QUARREL_VOICE_CODEC_H

#include "voice/frame.h"

/* ========================================================================== */
/* h.264, the one video codec every client of discord reads, through what    */
/* the system has: VideoToolbox on macOS, Media Foundation on Windows and     */
/* libavcodec on Linux. an encoded picture is its nal units one after the     */
/* other, each behind a start code of 00 00 00 01, which is called annex b.   */
/* ========================================================================== */

typedef struct VideoEncoder VideoEncoder;

typedef struct {
  // what pictures are encoded at, both even. a frame of another size is
  // scaled to it.
  uint32_t width, height;
  // how many pictures a second are to be expected, and the bits a second
  // they may take.
  uint32_t fps, bitrate;
  // a screen rather than a camera: text that stays sharp matters more than
  // motion that stays smooth.
  bool screen;
} VideoEncoding;

typedef struct {
  void *ctx;
  // a picture, encoded: `data` is only valid during the call. a keyframe
  // has its sps and its pps before its slices. `time` is the frame's. runs
  // on a thread of the encoder's, or inside video_encoder_push, one call at
  // a time and in the order the frames were pushed.
  void (*encoded)(void *ctx, const uint8_t *data, size_t len, uint64_t time,
                  bool keyframe);
} VideoEncoderEvents;

// an encoder for a call: no picture waits for the ones after it, so there
// are no b frames, and a keyframe only comes first and when asked for. the
// profile is constrained baseline, or main or high where the system's
// encoder has no other. null when the system has no encoder to give.
VideoEncoder *video_encoder_new(const VideoEncoding *how,
                                const VideoEncoderEvents *e);
// encodes a frame, which is read before this returns. `keyframe` asks for
// this picture to be one. one thread at a time. a frame the encoder has no
// room for is dropped rather than waited on.
void video_encoder_push(VideoEncoder *enc, const VideoFrame *f, bool keyframe);
// the bits a second from the next pictures on. any thread.
void video_encoder_set_bitrate(VideoEncoder *enc, uint32_t bitrate);
// waits for the pictures being encoded: `encoded` does not run once this
// returned. null is fine.
void video_encoder_free(VideoEncoder *enc);

typedef struct VideoDecoder VideoDecoder;

typedef struct {
  void *ctx;
  // a picture, decoded, only valid during the call. runs on a thread of the
  // decoder's, or inside video_decoder_push, one call at a time.
  void (*decoded)(void *ctx, const VideoFrame *f);
  // a picture could not be decoded, found out after video_decoder_push
  // returned true: the stream needs a keyframe to go on. any thread, may be
  // null.
  void (*failed)(void *ctx);
} VideoDecoderEvents;

// null when the system has no decoder to give.
VideoDecoder *video_decoder_new(const VideoDecoderEvents *e);
// decodes a whole picture, as an encoder gave it: the sps and the pps come
// with the keyframes, and the size may change at any of them. `time` is
// handed back with the frame. false when it cannot be decoded, the stream
// then needs a keyframe to go on. one thread at a time.
bool video_decoder_push(VideoDecoder *d, const uint8_t *data, size_t len,
                        uint64_t time);
// waits for the pictures being decoded: no callback runs once this
// returned. null is fine.
void video_decoder_free(VideoDecoder *d);

#endif
