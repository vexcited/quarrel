#include "voice/video.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "platform/platform.h"
#include "voice/codec.h"
#include "voice/h264.h"

// what a packet carries of a picture, so that it crosses any network whole
// with its header, its tag and its nonce.
constexpr size_t PIECE = 1100;

enum {
  RTCP_SENDER_REPORT = 200,
  RTCP_RECEIVER_REPORT = 201,
  // the application's own, which discord's server sends its reports in.
  RTCP_APP = 204,
  // feedback on the transport: which packets to send again.
  RTCP_TRANSPORT = 205,
  // and on the payload: that a keyframe is needed.
  RTCP_PAYLOAD = 206,
};

enum {
  FEEDBACK_NACK = 1,
  FEEDBACK_PLI = 1,
  FEEDBACK_FIR = 4,
  // the application's own, which is the bitrate the receiver estimates.
  FEEDBACK_APPLICATION = 15,
};

static void put16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v;
}

static uint16_t get16(const uint8_t *p) {
  return (uint16_t)(p[0] << 8 | p[1]);
}

static uint32_t get32(const uint8_t *p) {
  return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 |
         p[3];
}

uint32_t video_bitrate(uint32_t width, uint32_t height, uint32_t fps) {
  double bits = (double)width * height * fps * 0.07;

  return bits < 300000 ? 300000 : bits > 10000000 ? 10000000 : (uint32_t)bits;
}

/* ========================================================================== */
/* out.                                                                       */
/* ========================================================================== */

// the packets kept to be sent again, a second of them or more.
constexpr size_t HISTORY = 1024;
// a keyframe is large: the ones asked for are spaced, and one comes by
// itself now and then for whoever missed the asking.
constexpr double KEY_SPACING = 1;
constexpr double KEY_EVERY = 10;
constexpr double REPORT_EVERY = 2;
constexpr double ADAPT_EVERY = 1;
// a burst this long leaves the socket before the thread rests a moment.
constexpr uint32_t BURST = 24;

typedef struct {
  uint16_t sequence, len;
  uint32_t timestamp;
  bool marker, held;
  uint8_t data[PIECE];
} Sent;

struct VideoOut {
  VideoLink link;
  uint32_t ssrc, rtx_ssrc;
  VideoSending how;
  // when it was made, and the timestamp pictures count from.
  double start;
  uint32_t base;

  atomic_bool keyframe, paused;
  // what pictures may take now, which follows how the packets fare.
  atomic_uint bitrate;
  atomic_uint width, height;

  // the thread that gives frames.
  VideoEncoder *encoder;
  uint32_t encoder_bitrate;
  double due, keyed_at;

  // the encoder's thread.
  uint16_t sequence;
  uint8_t *restricted, *sealed;
  size_t restricted_cap, sealed_cap;
  uint32_t timestamp, burst;
  atomic_uint packets, bytes;

  // the packets sent, which the encoder's thread writes and the socket's
  // reads.
  pthread_mutex_t lock;
  Sent *history;
  uint16_t rtx_sequence;

  // the socket's thread.
  double reported_at, adapted_at;
  // the most the receiver says the way to it carries, 0 while unknown.
  uint32_t ceiling;
};

VideoOut *video_out_new(const VideoLink *link, uint32_t ssrc,
                        uint32_t rtx_ssrc, const VideoSending *how) {
  VideoOut *o = calloc(1, sizeof *o);

  if (o == nullptr) {
    return nullptr;
  }

  o->history = calloc(HISTORY, sizeof *o->history);

  if (o->history == nullptr) {
    free(o);
    return nullptr;
  }

  o->link = *link;
  o->ssrc = ssrc;
  o->rtx_ssrc = rtx_ssrc;
  o->how = *how;
  o->how.fps = how->fps > 0 ? how->fps : 30;
  o->start = platform_now();
  platform_random(&o->base, sizeof o->base);
  platform_random(&o->sequence, sizeof o->sequence);
  platform_random(&o->rtx_sequence, sizeof o->rtx_sequence);
  atomic_init(&o->bitrate, how->bitrate);
  atomic_init(&o->keyframe, true);
  pthread_mutex_init(&o->lock, nullptr);
  return o;
}

void video_out_free(VideoOut *o) {
  if (o == nullptr) {
    return;
  }

  video_encoder_free(o->encoder);
  pthread_mutex_destroy(&o->lock);
  free(o->history);
  free(o->restricted);
  free(o->sealed);
  free(o);
}

static void emit(void *ctx, const uint8_t *payload, size_t len, bool last) {
  VideoOut *o = ctx;
  RtpHeader h = {
    .type = RTP_H264,
    .marker = last,
    .sequence = o->sequence++,
    .timestamp = o->timestamp,
    .ssrc = o->ssrc,
  };

  pthread_mutex_lock(&o->lock);

  Sent *sent = &o->history[h.sequence % HISTORY];

  sent->sequence = h.sequence;
  sent->timestamp = h.timestamp;
  sent->marker = last;
  sent->len = (uint16_t)len;
  sent->held = true;
  memcpy(sent->data, payload, len);
  pthread_mutex_unlock(&o->lock);

  o->link.send(o->link.ctx, &h, payload, len);
  atomic_fetch_add(&o->packets, 1);
  atomic_fetch_add(&o->bytes, (uint32_t)len);

  // a keyframe is hundreds of packets, more than a socket takes at once.
  if (++o->burst >= BURST) {
    o->burst = 0;
    nanosleep(&(struct timespec){.tv_nsec = 1000000}, nullptr);
  }
}

// room for `need` bytes, what it held being of no use anymore.
static bool room(uint8_t **bytes, size_t *cap, size_t need) {
  if (need > *cap) {
    free(*bytes);
    *bytes = malloc(need);
    *cap = *bytes != nullptr ? need : 0;
  }

  return *bytes != nullptr;
}

static void on_encoded(void *ctx, const uint8_t *data, size_t len,
                       uint64_t time, bool keyframe) {
  VideoOut *o = ctx;

  // only a keyframe comes with an sps.
  if (keyframe &&
      room(&o->restricted, &o->restricted_cap, len + H264_RESTRICT_ROOM)) {
    size_t n = h264_restrict(data, len, o->restricted, o->restricted_cap);

    if (n != 0) {
      data = o->restricted;
      len = n;
    }
  }

  size_t cap = o->link.sealed_size(o->link.ctx, len);
  size_t n = room(&o->sealed, &o->sealed_cap, cap)
               ? o->link.seal(o->link.ctx, o->ssrc, data, len, o->sealed,
                              o->sealed_cap)
               : 0;

  // the keys are not there: the pictures after this one lean on it, so the
  // first that can be sent has to stand alone.
  if (n == 0) {
    atomic_store(&o->keyframe, true);
    return;
  }

  // a clock of 90 kHz, from microseconds.
  o->timestamp = o->base + (uint32_t)(time * 9 / 100);
  o->burst = 0;
  h264_packetize(o->sealed, n, PIECE, emit, o);
}

void video_out_frame(VideoOut *o, const VideoFrame *f) {
  double now = platform_now();
  uint32_t wide = 0, tall = 0;
  uint32_t bitrate = atomic_load(&o->bitrate);

  if (atomic_load(&o->paused) || f->width == 0 || f->height == 0 ||
      now < o->due) {
    return;
  }

  // no source films evenly: a picture may come half a period early, as long
  // as no more of them go in a second than were asked for.
  double period = 1.0 / o->how.fps;

  o->due = o->due + period > now + period / 2 ? o->due + period
                                              : now + period / 2;
  frame_fit(f->width, f->height, o->how.most_wide, o->how.most_tall, &wide,
            &tall);

  // a window that changed size is another stream to its encoder.
  if (o->encoder == nullptr || wide != atomic_load(&o->width) ||
      tall != atomic_load(&o->height)) {
    VideoEncoding how = {
      .width = wide,
      .height = tall,
      .fps = o->how.fps,
      .bitrate = bitrate,
      .screen = o->how.screen,
    };
    VideoEncoderEvents events = {o, on_encoded};

    video_encoder_free(o->encoder);
    o->encoder = video_encoder_new(&how, &events);
    o->encoder_bitrate = bitrate;
    atomic_store(&o->width, wide);
    atomic_store(&o->height, tall);
    atomic_store(&o->keyframe, true);
    o->keyed_at = 0;

    if (o->encoder == nullptr) {
      return;
    }
  }
  else if (bitrate != o->encoder_bitrate) {
    video_encoder_set_bitrate(o->encoder, bitrate);
    o->encoder_bitrate = bitrate;
  }

  bool key = now - o->keyed_at > KEY_EVERY;

  if (now - o->keyed_at > KEY_SPACING) {
    key |= atomic_exchange(&o->keyframe, false);
  }

  if (key) {
    o->keyed_at = now;
  }

  VideoFrame stamped = *f;

  stamped.time = (uint64_t)((now - o->start) * 1e6);
  video_encoder_push(o->encoder, &stamped, key);
}

void video_out_keyframe(VideoOut *o) {
  atomic_store(&o->keyframe, true);
}

void video_out_pause(VideoOut *o, bool paused) {
  // whoever starts watching has seen none of what came before.
  if (atomic_exchange(&o->paused, paused) && !paused) {
    atomic_store(&o->keyframe, true);
  }
}

void video_out_size(const VideoOut *o, uint32_t *width, uint32_t *height) {
  *width = atomic_load(&o->width);
  *height = atomic_load(&o->height);
}

// sends a packet again, behind the sequence it first went with.
static void resend(VideoOut *o, uint16_t sequence) {
  uint8_t payload[PIECE + 2];
  RtpHeader h = {.type = RTP_H264_RTX, .ssrc = o->rtx_ssrc};
  size_t len = 0;

  pthread_mutex_lock(&o->lock);

  const Sent *sent = &o->history[sequence % HISTORY];

  if (sent->held && sent->sequence == sequence) {
    h.marker = sent->marker;
    h.timestamp = sent->timestamp;
    h.sequence = o->rtx_sequence++;
    put16(payload, sequence);
    memcpy(payload + 2, sent->data, sent->len);
    len = (size_t)sent->len + 2;
  }

  pthread_mutex_unlock(&o->lock);

  if (len != 0) {
    o->link.send(o->link.ctx, &h, payload, len);
  }
}

// the bitrate follows what is lost on the way: less when much is, a
// little more when nearly nothing is.
static void adapt(VideoOut *o, uint8_t fraction) {
  double now = platform_now(), lost = fraction / 256.0;
  double bitrate = atomic_load(&o->bitrate);
  double most = o->ceiling != 0 && o->ceiling < o->how.bitrate
                  ? o->ceiling
                  : o->how.bitrate;
  double least = o->how.bitrate / 8.0 < 150000 ? o->how.bitrate / 8.0 : 150000;

  if (now - o->adapted_at < ADAPT_EVERY) {
    return;
  }

  o->adapted_at = now;

  if (lost > 0.1) {
    bitrate *= 1 - lost / 2;
  }
  else if (lost < 0.02) {
    bitrate *= 1.08;
  }

  bitrate = bitrate > most ? most : bitrate < least ? least : bitrate;
  atomic_store(&o->bitrate, (uint32_t)bitrate);
}

// the reports of a sender or a receiver report, each about one ssrc.
static void read_reports(VideoOut *o, const uint8_t *blocks, size_t count,
                         size_t len) {
  for (size_t i = 0; i < count && (i + 1) * 24 <= len; i++) {
    const uint8_t *block = blocks + i * 24;

    if (get32(block) == o->ssrc) {
      adapt(o, block[4]);
    }
  }
}

static void read_feedback(VideoOut *o, uint8_t type, uint8_t format,
                          const uint8_t *body, size_t len) {
  if (len < 8) {
    return;
  }

  uint32_t media = get32(body + 4);
  const uint8_t *items = body + 8;
  size_t left = len - 8;

  if (type == RTCP_TRANSPORT && format == FEEDBACK_NACK && media == o->ssrc) {
    // a sequence, then a bit for each of the 16 after it.
    for (; left >= 4; items += 4, left -= 4) {
      uint16_t first = get16(items), more = get16(items + 2);

      resend(o, first);

      for (int bit = 0; bit < 16; bit++) {
        if (more & (1 << bit)) {
          resend(o, (uint16_t)(first + bit + 1));
        }
      }
    }
  }
  else if (type == RTCP_PAYLOAD && format == FEEDBACK_PLI &&
           media == o->ssrc) {
    video_out_keyframe(o);
  }
  else if (type == RTCP_PAYLOAD && format == FEEDBACK_FIR) {
    for (; left >= 8; items += 8, left -= 8) {
      if (get32(items) == o->ssrc) {
        video_out_keyframe(o);
      }
    }
  }
  else if (type == RTCP_PAYLOAD && format == FEEDBACK_APPLICATION &&
           left >= 8 && memcmp(items, "REMB", 4) == 0) {
    // a mantissa of 18 bits under an exponent of 6.
    uint32_t packed = get32(items + 4) & 0x00ffffff;
    uint64_t bits = (uint64_t)(packed & 0x3ffff) << (packed >> 18);

    o->ceiling = bits > UINT32_MAX ? UINT32_MAX : (uint32_t)bits;
  }
}

void video_out_rtcp(VideoOut *o, const uint8_t *packet, size_t len) {
  // several packets come as one, each saying its length in words less one.
  for (size_t at = 0; at + 4 <= len;) {
    const uint8_t *p = packet + at;
    size_t size = ((size_t)get16(p + 2) + 1) * 4;
    uint8_t count = p[0] & 0x1f, type = p[1];

    if ((p[0] >> 6) != 2 || at + size > len) {
      return;
    }

    if (type == RTCP_SENDER_REPORT && size >= 28) {
      read_reports(o, p + 28, count, size - 28);
    }
    else if (type == RTCP_RECEIVER_REPORT && size >= 8) {
      read_reports(o, p + 8, count, size - 8);
    }
    else if (type == RTCP_TRANSPORT || type == RTCP_PAYLOAD) {
      read_feedback(o, type, count, p + 4, size - 4);
    }
    // how many watch an ssrc, a block of 12 bytes for each of them. discord's
    // own client stops its camera at none and starts it again at one, and
    // does nothing with what the gateway says they want.
    else if (type == RTCP_APP && size >= 12 && get32(p + 4) == o->ssrc &&
             memcmp(p + 8, "0SID", 4) == 0) {
      video_out_pause(o, count == 0);
    }

    at += size;
  }
}

void video_out_tick(VideoOut *o, double now) {
  uint8_t report[28] = {0x80, RTCP_SENDER_REPORT, 0, 6};

  if (now - o->reported_at < REPORT_EVERY || atomic_load(&o->packets) == 0) {
    return;
  }

  o->reported_at = now;

  // the time since 1900 in 32.32, and what the pictures' clock reads then.
  double ntp = now + 2208988800.0;
  uint32_t seconds = (uint32_t)ntp;

  put32(report + 4, o->ssrc);
  put32(report + 8, seconds);
  put32(report + 12, (uint32_t)((ntp - seconds) * 4294967296.0));
  put32(report + 16, o->base + (uint32_t)((now - o->start) * 90000));
  put32(report + 20, atomic_load(&o->packets));
  put32(report + 24, atomic_load(&o->bytes));
  o->link.send_rtcp(o->link.ctx, report, sizeof report);
}

/* ========================================================================== */
/* in.                                                                        */
/* ========================================================================== */

// the packets held while the ones before them are missing.
constexpr size_t WINDOW = 2048;
constexpr size_t HELD_MAX = 1500;
// a packet out of order is waited for this long before it is asked for,
// asked for again this often, and given up on after this long.
constexpr double REORDER = 0.01;
constexpr double NACK_EVERY = 0.06;
constexpr double GIVE_UP = 0.4;
constexpr size_t NACK_MOST = 64;
constexpr double PLI_EVERY = 0.5;
constexpr double RECEIVED_EVERY = 1;
// the pictures that may wait for the decoder.
constexpr size_t QUEUE_MOST = 30;

typedef struct {
  uint32_t timestamp;
  uint16_t sequence, len;
  bool marker, held;
} Held;

typedef struct Queued {
  struct Queued *next;
  size_t len;
  uint32_t timestamp;
  bool keyframe;
  uint8_t data[];
} Queued;

struct VideoIn {
  VideoLink link;
  uint32_t self_ssrc, ssrc, rtx_ssrc;
  Snowflake user_id;
  Picture *picture;

  // the socket's thread.
  Held *window;
  uint8_t *payloads;
  // the first packet not given to a picture yet, and the newest seen.
  uint16_t next, highest;
  bool started;
  // the first packet missing, and since when.
  uint16_t hole;
  double hole_since, nacked_at, pli_at, received_at;
  // pictures are dropped until one that needs none before it.
  bool need_key;
  H264Picture assembled;
  // for the reports: the sequences seen, counted past their wraps.
  uint32_t first_sequence, last_sequence, received;
  uint32_t expected_before, received_before;

  // the pictures on their way to the decoder's thread.
  pthread_t thread;
  bool threaded;
  pthread_mutex_t lock;
  pthread_cond_t wake;
  Queued *head, *tail;
  size_t queued;
  bool stop;
  // the decoder lost its footing: only a keyframe sets it right.
  atomic_bool broken;

  // the decoder's thread.
  VideoDecoder *decoder;
  bool waiting_key;
};

static void on_decoded(void *ctx, const VideoFrame *f) {
  VideoIn *in = ctx;

  picture_show(in->picture, f);
}

static void on_failed(void *ctx) {
  VideoIn *in = ctx;

  atomic_store(&in->broken, true);
}

static void decode(VideoIn *in, const Queued *q, uint8_t **room, size_t *cap) {
  if (in->waiting_key && !q->keyframe) {
    return;
  }

  if (q->len + 64 > *cap) {
    free(*room);
    *room = malloc(q->len + 64);
    *cap = *room != nullptr ? q->len + 64 : 0;
  }

  size_t n = *room != nullptr
               ? in->link.open(in->link.ctx, in->user_id, q->data, q->len,
                               *room, *cap)
               : 0;

  if (in->decoder == nullptr) {
    VideoDecoderEvents events = {in, on_decoded, on_failed};

    in->decoder = video_decoder_new(&events);
  }

  // the picture after one that failed leans on it.
  if (n == 0 || in->decoder == nullptr ||
      !video_decoder_push(in->decoder, *room, n,
                          (uint64_t)q->timestamp * 100 / 9)) {
    in->waiting_key = true;
    atomic_store(&in->broken, true);
    return;
  }

  in->waiting_key = false;
}

static void *decode_thread(void *arg) {
  VideoIn *in = arg;
  uint8_t *room = nullptr;
  size_t cap = 0;

  for (;;) {
    pthread_mutex_lock(&in->lock);

    while (!in->stop && in->head == nullptr) {
      pthread_cond_wait(&in->wake, &in->lock);
    }

    Queued *q = in->head;

    if (in->stop) {
      pthread_mutex_unlock(&in->lock);
      break;
    }

    in->head = q->next;
    in->tail = in->head == nullptr ? nullptr : in->tail;
    in->queued--;
    pthread_mutex_unlock(&in->lock);

    decode(in, q, &room, &cap);
    free(q);
  }

  free(room);
  return nullptr;
}

VideoIn *video_in_new(const VideoLink *link, uint32_t self_ssrc,
                      Snowflake user_id, uint32_t ssrc, uint32_t rtx_ssrc) {
  VideoIn *in = calloc(1, sizeof *in);

  if (in == nullptr) {
    return nullptr;
  }

  in->window = calloc(WINDOW, sizeof *in->window);
  in->payloads = malloc(WINDOW * HELD_MAX);
  in->picture = picture_new();

  if (in->window == nullptr || in->payloads == nullptr ||
      in->picture == nullptr) {
    picture_free(in->picture);
    free(in->window);
    free(in->payloads);
    free(in);
    return nullptr;
  }

  in->link = *link;
  in->self_ssrc = self_ssrc;
  in->user_id = user_id;
  in->ssrc = ssrc;
  in->rtx_ssrc = rtx_ssrc;
  in->need_key = true;
  in->waiting_key = true;
  pthread_mutex_init(&in->lock, nullptr);
  pthread_cond_init(&in->wake, nullptr);
  in->threaded =
    pthread_create(&in->thread, nullptr, decode_thread, in) == 0;
  return in;
}

void video_in_free(VideoIn *in) {
  if (in == nullptr) {
    return;
  }

  if (in->threaded) {
    pthread_mutex_lock(&in->lock);
    in->stop = true;
    pthread_cond_signal(&in->wake);
    pthread_mutex_unlock(&in->lock);
    pthread_join(in->thread, nullptr);
  }

  video_decoder_free(in->decoder);

  for (Queued *q = in->head; q != nullptr;) {
    Queued *next = q->next;

    free(q);
    q = next;
  }

  picture_free(in->picture);
  pthread_mutex_destroy(&in->lock);
  pthread_cond_destroy(&in->wake);
  h264_picture_free(&in->assembled);
  free(in->window);
  free(in->payloads);
  free(in);
}

Snowflake video_in_user(const VideoIn *in) {
  return in->user_id;
}

uint32_t video_in_ssrc(const VideoIn *in) {
  return in->ssrc;
}

uint32_t video_in_rtx_ssrc(const VideoIn *in) {
  return in->rtx_ssrc;
}

Picture *video_in_picture(VideoIn *in) {
  return in->picture;
}

static Held *held(VideoIn *in, uint16_t sequence) {
  Held *h = &in->window[sequence % WINDOW];

  return h->held && h->sequence == sequence ? h : nullptr;
}

static const uint8_t *payload_of(const VideoIn *in, uint16_t sequence) {
  return in->payloads + (size_t)(sequence % WINDOW) * HELD_MAX;
}

static void release(VideoIn *in, uint16_t sequence) {
  in->window[sequence % WINDOW].held = false;
}

// hands a whole picture to the decoder's thread.
static void deliver(VideoIn *in, uint32_t timestamp) {
  const H264Picture *p = &in->assembled;
  bool keyframe = h264_keyframe(p->data, p->len);

  if (p->broken || p->len == 0 || (in->need_key && !keyframe)) {
    return;
  }

  Queued *q = malloc(sizeof *q + p->len);

  if (q == nullptr) {
    return;
  }

  q->next = nullptr;
  q->len = p->len;
  q->timestamp = timestamp;
  q->keyframe = keyframe;
  memcpy(q->data, p->data, p->len);
  in->need_key = false;

  pthread_mutex_lock(&in->lock);

  // the decoder cannot keep up: what waits is dropped, and it starts again
  // from a keyframe.
  if (in->queued >= QUEUE_MOST) {
    for (Queued *old = in->head; old != nullptr;) {
      Queued *next = old->next;

      free(old);
      old = next;
    }

    in->head = in->tail = nullptr;
    in->queued = 0;
    in->need_key = !keyframe;

    // a picture that leans on the ones dropped shows nothing right.
    if (!keyframe) {
      pthread_mutex_unlock(&in->lock);
      free(q);
      return;
    }
  }

  if (in->tail != nullptr) {
    in->tail->next = q;
  }
  else {
    in->head = q;
  }

  in->tail = q;
  in->queued++;
  pthread_cond_signal(&in->wake);
  pthread_mutex_unlock(&in->lock);
}

// gives the decoder every picture that is whole from `next` on.
static void assemble(VideoIn *in) {
  for (;;) {
    const Held *first = held(in, in->next);
    uint16_t end = in->next;
    bool whole = false;

    if (first == nullptr) {
      return;
    }

    // a picture ends with its marked packet, or where the next one's
    // begin when that mark was lost.
    for (uint16_t s = in->next; (uint16_t)(s - in->next) < WINDOW - 1; s++) {
      const Held *h = held(in, s);

      if (h == nullptr) {
        break;
      }

      if (h->timestamp != first->timestamp) {
        end = (uint16_t)(s - 1);
        whole = true;
        break;
      }

      if (h->marker) {
        end = s;
        whole = true;
        break;
      }
    }

    if (!whole) {
      return;
    }

    uint32_t timestamp = first->timestamp;

    h264_picture_reset(&in->assembled);

    for (uint16_t s = in->next; s != (uint16_t)(end + 1); s++) {
      h264_picture_add(&in->assembled, payload_of(in, s), held(in, s)->len);
      release(in, s);
    }

    in->next = (uint16_t)(end + 1);
    deliver(in, timestamp);
  }
}

static void forget(VideoIn *in) {
  for (size_t i = 0; i < WINDOW; i++) {
    in->window[i].held = false;
  }

  in->hole_since = 0;
  in->need_key = true;
}

void video_in_packet(VideoIn *in, const RtpHeader *h, const uint8_t *payload,
                     size_t len, double now) {
  uint16_t sequence = h->sequence;

  // a packet sent again comes behind the sequence it first went with.
  if (h->ssrc == in->rtx_ssrc && in->rtx_ssrc != 0) {
    if (len <= 2 || h->type != RTP_H264_RTX) {
      return;
    }

    sequence = get16(payload);
    payload += 2;
    len -= 2;
  }
  else if (h->type != RTP_H264) {
    return;
  }

  if (len == 0 || len > HELD_MAX) {
    return;
  }

  if (!in->started) {
    in->started = true;
    in->next = in->highest = sequence;
    in->first_sequence = in->last_sequence = sequence;
    in->received_at = now;
  }

  int16_t ahead = (int16_t)(sequence - in->next);

  // late, or twice.
  if (ahead < 0 || held(in, sequence) != nullptr) {
    return;
  }

  // too far ahead to be the same run of packets.
  if ((size_t)ahead >= WINDOW) {
    forget(in);
    in->next = in->highest = sequence;
  }

  Held *slot = &in->window[sequence % WINDOW];

  slot->timestamp = h->timestamp;
  slot->sequence = sequence;
  slot->len = (uint16_t)len;
  slot->marker = h->marker;
  slot->held = true;
  memcpy(in->payloads + (size_t)(sequence % WINDOW) * HELD_MAX, payload, len);
  in->received++;

  if ((int16_t)(sequence - in->highest) > 0) {
    in->last_sequence += (uint16_t)(sequence - in->highest);
    in->highest = sequence;
  }

  assemble(in);
}

// the sequences missing between the next packet and the newest.
static size_t missing(VideoIn *in, uint16_t *out) {
  size_t count = 0;

  for (uint16_t s = in->next;
       count < NACK_MOST && (int16_t)(in->highest - s) > 0; s++) {
    if (held(in, s) == nullptr) {
      out[count++] = s;
    }
  }

  return count;
}

static void feedback(VideoIn *in, uint8_t type, uint8_t format,
                     const uint8_t *items, size_t len) {
  uint8_t packet[12 + NACK_MOST * 4] = {(uint8_t)(0x80 | format), type};

  put16(packet + 2, (uint16_t)(2 + len / 4));
  put32(packet + 4, in->self_ssrc);
  put32(packet + 8, in->ssrc);
  memcpy(packet + 12, items, len);
  in->link.send_rtcp(in->link.ctx, packet, 12 + len);
}

static void nack(VideoIn *in, const uint16_t *lost, size_t count) {
  uint8_t items[NACK_MOST * 4];
  size_t len = 0;

  // a sequence, then a bit for each of the 16 after it that is lost too.
  for (size_t i = 0; i < count;) {
    uint16_t first = lost[i++], more = 0;

    while (i < count && (uint16_t)(lost[i] - first) <= 16) {
      more |= (uint16_t)(1 << ((uint16_t)(lost[i] - first) - 1));
      i++;
    }

    put16(items + len, first);
    put16(items + len + 2, more);
    len += 4;
  }

  feedback(in, RTCP_TRANSPORT, FEEDBACK_NACK, items, len);
}

// lets go of the picture a packet is missing from: the packets before the
// hole, then the ones after it until one that begins another picture.
static void skip(VideoIn *in) {
  const Held *before =
    in->hole != in->next ? held(in, (uint16_t)(in->hole - 1)) : nullptr;
  uint16_t s = in->next;

  for (; s != in->hole; s++) {
    release(in, s);
  }

  for (; (int16_t)(in->highest - s) >= 0; s++) {
    const Held *h = held(in, s);

    if (h == nullptr) {
      continue;
    }

    if ((before == nullptr || h->timestamp != before->timestamp) &&
        h264_begins(payload_of(in, s), h->len)) {
      break;
    }

    release(in, s);
  }

  in->next = s;
  in->hole_since = 0;
  in->need_key = true;
  assemble(in);
}

static void report(VideoIn *in) {
  uint8_t packet[32] = {0x81, RTCP_RECEIVER_REPORT, 0, 7};
  uint32_t expected = in->last_sequence - in->first_sequence + 1;
  uint32_t expected_now = expected - in->expected_before;
  uint32_t received_now = in->received - in->received_before;
  uint32_t lost = expected > in->received ? expected - in->received : 0;
  uint32_t lost_now =
    expected_now > received_now ? expected_now - received_now : 0;

  in->expected_before = expected;
  in->received_before = in->received;

  put32(packet + 4, in->self_ssrc);
  put32(packet + 8, in->ssrc);
  packet[12] = expected_now != 0 ? (uint8_t)(lost_now * 256 / expected_now) : 0;
  packet[13] = (uint8_t)(lost >> 16);
  put16(packet + 14, (uint16_t)lost);
  put32(packet + 16, in->last_sequence);
  in->link.send_rtcp(in->link.ctx, packet, sizeof packet);
}

void video_in_tick(VideoIn *in, double now) {
  uint16_t lost[NACK_MOST];

  if (!in->started) {
    return;
  }

  size_t count = missing(in, lost);

  if (count == 0) {
    in->hole_since = 0;
  }
  else {
    if (in->hole_since == 0 || in->hole != lost[0]) {
      in->hole = lost[0];
      in->hole_since = now;
      in->nacked_at = 0;
    }

    if (now - in->hole_since > GIVE_UP) {
      skip(in);
    }
    else if (now - in->hole_since > REORDER &&
             now - in->nacked_at > NACK_EVERY) {
      in->nacked_at = now;
      nack(in, lost, count);
    }
  }

  if (atomic_exchange(&in->broken, false)) {
    in->need_key = true;
  }

  if (in->need_key && now - in->pli_at > PLI_EVERY) {
    in->pli_at = now;
    feedback(in, RTCP_PAYLOAD, FEEDBACK_PLI, nullptr, 0);
  }

  if (now - in->received_at > RECEIVED_EVERY) {
    in->received_at = now;
    report(in);
  }
}
