#ifndef QUARREL_VOICE_FRAME_H
#define QUARREL_VOICE_FRAME_H

#include <stddef.h>
#include <stdint.h>

/* ========================================================================== */
/* a picture as it goes from a camera or a screen to an encoder, and from a   */
/* decoder to the window. whoever hands one over owns it: it is only valid    */
/* during the call it is given to.                                            */
/* ========================================================================== */

typedef enum : uint8_t {
  // one plane, four bytes a pixel in that order, the last one left alone.
  FRAME_BGRA,
  FRAME_RGBA,
  // a plane of luma, then the two chromas side by side in one plane, at
  // half the size each way.
  FRAME_NV12,
  // a plane of luma, then one for each chroma, at half the size each way.
  FRAME_I420,
  // one plane, luma and a chroma in turn: y u y v, the chromas at half the
  // width.
  FRAME_YUY2,
} FrameFormat;

typedef struct {
  FrameFormat format;
  // in pixels. a yuv picture of an odd size has its chroma planes rounded
  // up.
  uint32_t width, height;
  const uint8_t *planes[3];
  // the bytes from a row to the next.
  uint32_t strides[3];
  // flipped left to right, as its owner expects to see themselves: who it is
  // sent to sees it flipped back.
  bool mirrored;
  // how its yuv reads: bt.709 rather than bt.601, and 0 to 255 rather than
  // 16 to 235.
  bool bt709, full_range;
  // when it was taken or is to be shown, in microseconds of a clock that
  // only goes on.
  uint64_t time;
  // on macOS, the CVPixelBufferRef it is, its planes then null unless the
  // buffer is locked. null elsewhere.
  void *native;
} VideoFrame;

/* ========================================================================== */
/* pixels, converted on the cpu. any thread.                                  */
/* ========================================================================== */

// the size a picture of `width` by `height` is sent at to fit in `most_wide`
// by `most_tall` with its shape kept: even both ways, never larger than the
// picture.
void frame_fit(uint32_t width, uint32_t height, uint32_t most_wide,
               uint32_t most_tall, uint32_t *out_width, uint32_t *out_height);

// what an i420 picture of this size holds in bytes, its three planes one
// after the other with no padding.
size_t frame_i420_size(uint32_t width, uint32_t height);

// writes `f` as bt.601 i420 in the studio range, `width` by `height`, scaled
// when its size is another and flipped back when it is mirrored. `out`
// holds frame_i420_size bytes, `width` and `height` are even. false for a
// frame without planes.
bool frame_to_i420(const VideoFrame *f, uint8_t *out, uint32_t width,
                   uint32_t height);

// writes `f` as rgba at its own size, `stride` bytes a row, opaque. false
// for a frame without planes.
bool frame_to_rgba(const VideoFrame *f, uint8_t *out, uint32_t stride);

#endif
