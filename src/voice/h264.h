#ifndef QUARREL_VOICE_H264_H
#define QUARREL_VOICE_H264_H

#include <stddef.h>
#include <stdint.h>

/* ========================================================================== */
/* h.264 between a picture, its nal units behind start codes, and the rtp     */
/* payloads it travels in: a nal alone, several small ones together, or one   */
/* cut into fragments. start codes are found as discord's libdave finds       */
/* them, so that a picture sealed end to end is put back together byte for    */
/* byte.                                                                      */
/* ========================================================================== */

constexpr uint8_t NAL_SLICE = 1;
constexpr uint8_t NAL_IDR = 5;
constexpr uint8_t NAL_SPS = 7;
constexpr uint8_t NAL_PPS = 8;

// the next nal of a picture from `*at` on, without its start code. false
// when there is none left.
bool h264_next(const uint8_t *data, size_t len, size_t *at,
               const uint8_t **nal, size_t *nal_len);

// whether a picture can be decoded without the ones before it.
[[gnu::pure]] bool h264_keyframe(const uint8_t *data, size_t len);
// whether a payload is the first of its picture: parameters, or a slice
// that starts at the picture's first block. a picture sealed end to end
// leaves the bytes this reads in the clear.
[[gnu::pure]] bool h264_begins(const uint8_t *payload, size_t len);

// the most h264_restrict adds to a picture.
constexpr size_t H264_RESTRICT_ROOM = 64;

// copies a picture with its sps saying that no picture is held back for a
// later one. discord's clients write any other sps again as they receive
// it, before they open what was sealed end to end, and the seal does not
// fit a picture whose bytes moved. gives the length written, 0 when `cap`
// is short.
size_t h264_restrict(const uint8_t *data, size_t len, uint8_t *out,
                     size_t cap);

// cuts a picture into payloads of `most` bytes at most, each given to
// `emit` with whether it is the picture's last.
void h264_packetize(const uint8_t *data, size_t len, size_t most,
                    void (*emit)(void *ctx, const uint8_t *payload, size_t len,
                                 bool last),
                    void *ctx);

// a picture being put back together from its payloads.
typedef struct {
  uint8_t *data;
  size_t len, cap;
  // a nal cut into fragments is open.
  bool fragmented;
  bool broken;
} H264Picture;

// starts a picture over, its room kept.
void h264_picture_reset(H264Picture *p);
// adds the next payload of the picture, in order. false when it is not
// h.264 as rtp carries it, the picture is then of no use.
bool h264_picture_add(H264Picture *p, const uint8_t *payload, size_t len);
void h264_picture_free(H264Picture *p);

#endif
