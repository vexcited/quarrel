#include "voice/h264.h"

#include <stdlib.h>
#include <string.h>

constexpr uint8_t TYPE = 0x1f;
constexpr uint8_t STAP_A = 24;
constexpr uint8_t FU_A = 28;
static const uint8_t START[] = {0, 0, 0, 1};

// the start code at or after `from`: where it begins and where its nal
// does. a zero before 00 00 01 is the code's own, one zero and no more.
static bool find_start(const uint8_t *data, size_t len, size_t from,
                       size_t *code, size_t *nal) {
  for (size_t i = from; i + 3 < len;) {
    if (data[i + 2] > 1) {
      i += 3;
    }
    else if (data[i + 2] == 1) {
      if (data[i] == 0 && data[i + 1] == 0) {
        *code = i > from && data[i - 1] == 0 ? i - 1 : i;
        *nal = i + 3;
        return true;
      }

      i += 3;
    }
    else {
      i++;
    }
  }

  return false;
}

bool h264_next(const uint8_t *data, size_t len, size_t *at,
               const uint8_t **nal, size_t *nal_len) {
  size_t code = 0, start = 0, next_code = 0, next = 0;

  if (!find_start(data, len, *at, &code, &start)) {
    return false;
  }

  size_t end = find_start(data, len, start, &next_code, &next) ? next_code
                                                                : len;

  *nal = data + start;
  *nal_len = end - start;
  // the search for the one after starts on its code.
  *at = end;
  return true;
}

bool h264_keyframe(const uint8_t *data, size_t len) {
  const uint8_t *nal = nullptr;
  size_t at = 0, nal_len = 0;

  while (h264_next(data, len, &at, &nal, &nal_len)) {
    uint8_t type = nal_len != 0 ? nal[0] & TYPE : 0;

    if (type == NAL_IDR || type == NAL_SPS) {
      return true;
    }
  }

  return false;
}

bool h264_begins(const uint8_t *payload, size_t len) {
  if (len < 3) {
    return false;
  }

  uint8_t type = payload[0] & TYPE;
  const uint8_t *slice = payload + 1;

  if (type == FU_A) {
    if (!(payload[1] & 0x80)) {
      return false;
    }

    type = payload[1] & TYPE;
    slice = payload + 2;
  }

  // a slice says first which block it starts at, as a number whose zero is
  // a single set bit.
  if (type == NAL_SLICE || type == NAL_IDR) {
    return (slice[0] & 0x80) != 0;
  }

  return true;
}

/* ========================================================================== */
/* the sps, which says how many pictures a decoder may hold back.             */
/* ========================================================================== */

// an sps longer than this is left as it is.
constexpr size_t SPS_MOST = 256;
// what writing one again adds at most, its escapes included.
constexpr size_t SPS_GROWTH = 16;

typedef struct {
  uint8_t *v;
  size_t len, at;
  bool over;
} Bits;

static uint32_t take(Bits *b, unsigned n) {
  uint32_t v = 0;

  for (; n > 0; n--, b->at++) {
    if (b->at >= b->len * 8) {
      b->over = true;
      return 0;
    }

    v = v << 1 | (b->v[b->at / 8] >> (7 - b->at % 8) & 1);
  }

  return v;
}

// an exp-golomb number.
static uint32_t take_number(Bits *b) {
  unsigned zeros = 0;

  while (take(b, 1) == 0 && !b->over && zeros < 32) {
    zeros++;
  }

  if (zeros >= 32) {
    b->over = true;
  }

  return b->over ? 0 : (1u << zeros) - 1 + take(b, zeros);
}

static void give(Bits *b, uint32_t v, unsigned n) {
  for (; n > 0; n--, b->at++) {
    if (b->at >= b->len * 8) {
      b->over = true;
      return;
    }

    uint8_t bit = (uint8_t)(0x80 >> b->at % 8);

    if (v >> (n - 1) & 1) {
      b->v[b->at / 8] |= bit;
    }
    else {
      b->v[b->at / 8] &= (uint8_t)~bit;
    }
  }
}

static void give_number(Bits *b, uint32_t v) {
  unsigned zeros = 0;

  for (uint32_t rest = v + 1; rest > 1; rest >>= 1) {
    zeros++;
  }

  give(b, 0, zeros);
  give(b, v + 1, zeros + 1);
}

static void skip_scaling(Bits *b, unsigned size) {
  int last = 8, next = 8;

  for (unsigned i = 0; i < size && !b->over; i++) {
    if (next != 0) {
      uint32_t v = take_number(b);

      next = (last + (v & 1 ? (int)(v / 2 + 1) : -(int)(v / 2)) + 256) % 256;
    }

    last = next == 0 ? last : next;
  }
}

static void skip_hrd(Bits *b) {
  uint32_t count = take_number(b);

  take(b, 8);

  for (uint32_t i = 0; i <= count && !b->over; i++) {
    take_number(b);
    take_number(b);
    take(b, 1);
  }

  take(b, 20);
}

// writes an sps again with the restriction webrtc gives every sps it sends
// or receives: no picture is held back for a later one. gives its length,
// 0 when it says so already or cannot be read.
static size_t restrict_sps(const uint8_t *nal, size_t len, uint8_t *out,
                           size_t cap) {
  uint8_t rbsp[SPS_MOST + SPS_GROWTH] = {};
  Bits b = {.v = rbsp};

  // without the bytes that keep a start code from showing up in it.
  for (size_t i = 1, zeros = 0; i < len; i++) {
    if (zeros >= 2 && nal[i] == 3) {
      zeros = 0;
      continue;
    }

    if (b.len == SPS_MOST) {
      return 0;
    }

    zeros = nal[i] == 0 ? zeros + 1 : 0;
    rbsp[b.len++] = nal[i];
  }

  uint32_t profile = take(&b, 8);

  take(&b, 16);
  take_number(&b);

  // the profiles past main say more before the numbers.
  if (profile == 100 || profile == 110 || profile == 122 || profile == 244 ||
      profile == 44 || profile == 83 || profile == 86 || profile == 118 ||
      profile == 128 || profile == 138 || profile == 139 || profile == 134 ||
      profile == 135) {
    uint32_t chroma = take_number(&b);

    if (chroma == 3) {
      take(&b, 1);
    }

    take_number(&b);
    take_number(&b);
    take(&b, 1);

    if (take(&b, 1)) {
      for (unsigned i = 0; i < (chroma == 3 ? 12u : 8u); i++) {
        if (take(&b, 1)) {
          skip_scaling(&b, i < 6 ? 16 : 64);
        }
      }
    }
  }

  take_number(&b);

  switch (take_number(&b)) {
    case 0:
      take_number(&b);
      break;
    case 1:
      take(&b, 1);
      take_number(&b);
      take_number(&b);

      for (uint32_t n = take_number(&b); n > 0 && !b.over; n--) {
        take_number(&b);
      }

      break;
    default:
      break;
  }

  uint32_t references = take_number(&b);

  take(&b, 1);
  take_number(&b);
  take_number(&b);

  if (!take(&b, 1)) {
    take(&b, 1);
  }

  take(&b, 1);

  if (take(&b, 1)) {
    for (int i = 0; i < 4; i++) {
      take_number(&b);
    }
  }

  // what follows is written again from `at`: all the sps says of how it is
  // shown, the restriction alone, or its last two numbers.
  size_t at = b.at;
  bool shown = take(&b, 1), whole = true;

  if (shown) {
    if (take(&b, 1) && take(&b, 8) == 255) {
      take(&b, 32);
    }

    if (take(&b, 1)) {
      take(&b, 1);
    }

    if (take(&b, 1)) {
      take(&b, 4);

      if (take(&b, 1)) {
        take(&b, 24);
      }
    }

    if (take(&b, 1)) {
      take_number(&b);
      take_number(&b);
    }

    if (take(&b, 1)) {
      take(&b, 32);
      take(&b, 32);
      take(&b, 1);
    }

    bool nal_hrd = take(&b, 1);

    if (nal_hrd) {
      skip_hrd(&b);
    }

    bool vcl_hrd = take(&b, 1);

    if (vcl_hrd) {
      skip_hrd(&b);
    }

    if (nal_hrd || vcl_hrd) {
      take(&b, 1);
    }

    take(&b, 1);
    at = b.at;

    if (take(&b, 1)) {
      take(&b, 1);

      for (int i = 0; i < 4; i++) {
        take_number(&b);
      }

      at = b.at;

      uint32_t reordered = take_number(&b), held = take_number(&b);

      if (!b.over && reordered == 0 && held <= references) {
        return 0;
      }

      whole = false;
    }
  }

  if (b.over) {
    return 0;
  }

  b = (Bits){.v = rbsp, .len = sizeof rbsp, .at = at};

  // it says how it is shown from now on, and nothing but the restriction.
  if (!shown) {
    give(&b, 0x100, 9);
  }

  // that it has one, that vectors may leave the picture, then the sizes the
  // standard takes when none are said.
  if (whole) {
    give(&b, 3, 2);
    give_number(&b, 2);
    give_number(&b, 1);
    give_number(&b, 16);
    give_number(&b, 16);
  }

  give_number(&b, 0);
  give_number(&b, references);
  // the bit that ends it, then zeros up to a whole byte.
  give(&b, 1, 1);
  give(&b, 0, (unsigned)((8 - b.at % 8) % 8));

  if (b.over || cap == 0) {
    return 0;
  }

  size_t n = 0;

  out[n++] = nal[0];

  for (size_t i = 0, zeros = 0; i < b.at / 8; i++) {
    bool escaped = zeros >= 2 && rbsp[i] <= 3;

    if (n + escaped >= cap) {
      return 0;
    }

    if (escaped) {
      out[n++] = 3;
      zeros = 0;
    }

    out[n++] = rbsp[i];
    zeros = rbsp[i] == 0 ? zeros + 1 : 0;
  }

  return n;
}

size_t h264_restrict(const uint8_t *data, size_t len, uint8_t *out,
                     size_t cap) {
  const uint8_t *nal = nullptr;
  size_t at = 0, nal_len = 0, n = 0;

  while (h264_next(data, len, &at, &nal, &nal_len)) {
    if (cap - n < sizeof START + nal_len) {
      return 0;
    }

    memcpy(out + n, START, sizeof START);
    n += sizeof START;

    size_t fresh = nal_len != 0 && (nal[0] & TYPE) == NAL_SPS
                     ? restrict_sps(nal, nal_len, out + n, cap - n)
                     : 0;

    if (fresh == 0) {
      memcpy(out + n, nal, nal_len);
      fresh = nal_len;
    }

    n += fresh;
  }

  return n;
}

void h264_packetize(const uint8_t *data, size_t len, size_t most,
                    void (*emit)(void *ctx, const uint8_t *payload, size_t len,
                                 bool last),
                    void *ctx) {
  const uint8_t *nal = nullptr, *next_nal = nullptr;
  size_t at = 0, nal_len = 0, next_len = 0;
  uint8_t *piece = malloc(most);
  bool more = h264_next(data, len, &at, &nal, &nal_len);

  while (piece != nullptr && more) {
    more = h264_next(data, len, &at, &next_nal, &next_len);

    if (nal_len != 0 && nal_len <= most) {
      emit(ctx, nal, nal_len, !more);
    }
    else if (nal_len != 0) {
      // fragments: the nal's header is told in two bytes at the start of
      // each, with whether it is the first or the last.
      const uint8_t *body = nal + 1;
      size_t left = nal_len - 1, room = most - 2;
      bool first = true;

      while (left != 0) {
        size_t take = left < room ? left : room;
        bool end = take == left;

        piece[0] = (uint8_t)((nal[0] & ~TYPE) | FU_A);
        piece[1] = (uint8_t)((first ? 0x80 : 0) | (end ? 0x40 : 0) |
                             (nal[0] & TYPE));
        memcpy(piece + 2, body, take);
        emit(ctx, piece, take + 2, end && !more);
        body += take;
        left -= take;
        first = false;
      }
    }

    nal = next_nal;
    nal_len = next_len;
  }

  free(piece);
}

void h264_picture_reset(H264Picture *p) {
  p->len = 0;
  p->fragmented = false;
  p->broken = false;
}

void h264_picture_free(H264Picture *p) {
  free(p->data);
  *p = (H264Picture){};
}

static bool put(H264Picture *p, const uint8_t *bytes, size_t len) {
  if (p->len + len > p->cap) {
    size_t cap = (p->len + len) * 2 + 4096;
    uint8_t *grown = realloc(p->data, cap);

    if (grown == nullptr) {
      return false;
    }

    p->data = grown;
    p->cap = cap;
  }

  memcpy(p->data + p->len, bytes, len);
  p->len += len;
  return true;
}

static bool add(H264Picture *p, const uint8_t *payload, size_t len) {
  if (len < 2) {
    return false;
  }

  uint8_t type = payload[0] & TYPE;

  if (type == FU_A) {
    bool first = payload[1] & 0x80;
    uint8_t header = (uint8_t)((payload[0] & ~TYPE) | (payload[1] & TYPE));

    if (first) {
      if (!put(p, START, sizeof START) || !put(p, &header, 1)) {
        return false;
      }

      p->fragmented = true;
    }
    else if (!p->fragmented) {
      return false;
    }

    if (payload[1] & 0x40) {
      p->fragmented = false;
    }

    return put(p, payload + 2, len - 2);
  }

  if (p->fragmented) {
    return false;
  }

  if (type == STAP_A) {
    size_t at = 1;

    while (at + 2 <= len) {
      size_t size = (size_t)payload[at] << 8 | payload[at + 1];

      at += 2;

      if (size == 0 || at + size > len || !put(p, START, sizeof START) ||
          !put(p, payload + at, size)) {
        return false;
      }

      at += size;
    }

    return at == len;
  }

  // anything else under 24 is a nal alone.
  return type != 0 && type < STAP_A && put(p, START, sizeof START) &&
         put(p, payload, len);
}

bool h264_picture_add(H264Picture *p, const uint8_t *payload, size_t len) {
  if (p->broken || !add(p, payload, len)) {
    p->broken = true;
    return false;
  }

  return true;
}
