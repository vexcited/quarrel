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
