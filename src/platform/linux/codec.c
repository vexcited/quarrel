#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "voice/codec.h"

/* ========================================================================== */
/* h.264 through libavcodec, with whichever codecs the distribution built it  */
/* with: x264 and its own decoder on most, openh264 alone for both ways on    */
/* fedora. everything runs in software. a thread of its own encodes, another  */
/* decodes, so that neither the capture nor the network waits for a picture.  */
/* ========================================================================== */

// no keyframe comes by itself: this is what x264 reads as never.
constexpr int GOP = 1 << 30;
// the pictures that may wait to be decoded. a stream that fell this far
// behind starts again from a keyframe.
constexpr size_t QUEUE_MOST = 256;
// the times of the frames being encoded, found again by their number.
constexpr size_t TIMES = 64;

// libavcodec tells every lost slice on stderr otherwise.
static void quiet(void) {
  av_log_set_level(AV_LOG_FATAL);
}

static void complain(const char *what, int code) {
  char why[AV_ERROR_MAX_STRING_SIZE];

  av_strerror(code, why, sizeof why);
  fprintf(stderr, "quarrel: %s: %s\n", what, why);
}

// the nal after `*at` of an annex b stream and its length, null at the end.
// a start code is 00 00 01 with any zeros before it.
static const uint8_t *next_nal(const uint8_t *p, size_t size, size_t *at,
                               size_t *len) {
  size_t i = *at;

  while (i + 3 <= size && !(p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1)) {
    i++;
  }

  if (i + 3 > size) {
    return nullptr;
  }

  size_t start = i + 3, end = start;

  while (end + 3 <= size &&
         !(p[end] == 0 && p[end + 1] == 0 && p[end + 2] == 1)) {
    end++;
  }

  if (end + 3 > size) {
    end = size;
  }

  *at = end;

  // no nal ends with a zero: these belong to the next start code.
  while (end > start && p[end - 1] == 0) {
    end--;
  }

  *len = end - start;
  return p + start;
}

enum : uint8_t {
  NAL_IDR = 5,
  NAL_SPS = 7,
  NAL_PPS = 8
};

/* ========================================================================== */
/* the encoder.                                                               */
/* ========================================================================== */

// a frame copied for the thread, its rows packed.
typedef struct {
  VideoFrame f;
  uint8_t *bytes;
  size_t cap;
  bool keyframe;
} Held;

struct VideoEncoder {
  VideoEncoding how;
  VideoEncoderEvents e;
  // the bits a second asked for, which the thread follows.
  atomic_uint bitrate;

  pthread_t thread;
  pthread_mutex_t lock;
  pthread_cond_t wake;
  // with the lock held: one frame waits while another is encoded, and a
  // keyframe asked for with a frame that was dropped goes with the next.
  Held waiting;
  bool full, owed, stop;

  // the thread's own.
  Held taken;
  const AVCodec *codec;
  AVCodecContext *ctx;
  AVFrame *frame;
  AVPacket *pkt;
  // what the context was opened with, and whether it follows another
  // without being opened again.
  uint32_t opened;
  bool live;
  int64_t count;
  uint64_t times[TIMES];
  uint8_t *i420, *out, *sets;
  size_t out_cap, sets_len;
};

// the bytes a row of each plane holds and how many rows it has.
static void layout(const VideoFrame *f, uint32_t wide[3], uint32_t rows[3]) {
  uint32_t half_wide = (f->width + 1) / 2, half_tall = (f->height + 1) / 2;

  wide[1] = wide[2] = rows[1] = rows[2] = 0;
  rows[0] = f->height;

  switch (f->format) {
    case FRAME_BGRA:
    case FRAME_RGBA:
      wide[0] = f->width * 4;
      break;
    case FRAME_NV12:
      wide[0] = f->width;
      wide[1] = half_wide * 2;
      rows[1] = half_tall;
      break;
    case FRAME_I420:
      wide[0] = f->width;
      wide[1] = wide[2] = half_wide;
      rows[1] = rows[2] = half_tall;
      break;
    case FRAME_YUY2:
      wide[0] = half_wide * 4;
      break;
  }
}

static bool hold(Held *h, const VideoFrame *f, bool keyframe) {
  uint32_t wide[3], rows[3];
  size_t need = 0;

  if (f->planes[0] == nullptr || f->width == 0 || f->height == 0) {
    return false;
  }

  layout(f, wide, rows);

  for (int i = 0; i < 3; i++) {
    if (rows[i] > 0 && f->planes[i] == nullptr) {
      return false;
    }

    need += (size_t)wide[i] * rows[i];
  }

  if (need > h->cap) {
    uint8_t *grown = realloc(h->bytes, need);

    if (grown == nullptr) {
      return false;
    }

    h->bytes = grown;
    h->cap = need;
  }

  uint8_t *to = h->bytes;

  h->f = *f;
  h->f.native = nullptr;
  h->keyframe = keyframe;

  for (int i = 0; i < 3; i++) {
    h->f.planes[i] = rows[i] > 0 ? to : nullptr;
    h->f.strides[i] = wide[i];

    for (uint32_t y = 0; y < rows[i]; y++, to += wide[i]) {
      memcpy(to, f->planes[i] + (size_t)y * f->strides[i], wide[i]);
    }
  }

  return true;
}

// 0 for x264, 1 for openh264, 2 for another that runs on the cpu, -1 for
// what does not encode h.264 there.
static int rank(const AVCodec *c) {
  if (!av_codec_is_encoder(c) || c->id != AV_CODEC_ID_H264 ||
      (c->capabilities & (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_HYBRID))) {
    return -1;
  }

  return strcmp(c->name, "libx264") == 0       ? 0
         : strcmp(c->name, "libopenh264") == 0 ? 1
                                               : 2;
}

static void set_rate(AVCodecContext *ctx, uint32_t bitrate) {
  // half a second of it may be spent at once, which a keyframe needs. more
  // would make a keyframe a burst that takes as long to send.
  ctx->bit_rate = bitrate;
  ctx->rc_max_rate = bitrate;
  ctx->rc_buffer_size = (int)(bitrate / 2);
}

// the parameter sets a keyframe goes behind when the encoder gave it none.
static void keep_sets(VideoEncoder *enc, const uint8_t *data, size_t size) {
  size_t at = 0, len;
  uint8_t *sets = malloc(size + size / 3 + 4);

  if (sets == nullptr) {
    return;
  }

  free(enc->sets);
  enc->sets = sets;
  enc->sets_len = 0;

  for (const uint8_t *nal; (nal = next_nal(data, size, &at, &len));) {
    uint8_t type = len > 0 ? nal[0] & 31 : 0;

    if (type == NAL_SPS || type == NAL_PPS) {
      memcpy(sets + enc->sets_len, (uint8_t[]){0, 0, 0, 1}, 4);
      memcpy(sets + enc->sets_len + 4, nal, len);
      enc->sets_len += 4 + len;
    }
  }
}

static AVCodecContext *open_with(VideoEncoder *enc, const AVCodec *codec,
                                 uint32_t bitrate) {
  AVCodecContext *ctx = avcodec_alloc_context3(codec);
  AVDictionary *options = nullptr;
  uint32_t fps = enc->how.fps;
  size_t pixels = (size_t)enc->how.width * enc->how.height;
  long cores = sysconf(_SC_NPROCESSORS_ONLN);
  // each thread encodes a slice of its own, and a slice costs a few bits.
  int threads = pixels > 1280 * 720 ? 4 : pixels > 640 * 360 ? 2 : 1;

  if (ctx == nullptr) {
    return nullptr;
  }

  threads = cores < threads ? (int)(cores > 0 ? cores : 1) : threads;

  ctx->width = (int)enc->how.width;
  ctx->height = (int)enc->how.height;
  ctx->pix_fmt = AV_PIX_FMT_YUV420P;
  ctx->time_base = (AVRational){1, (int)fps};
  ctx->framerate = (AVRational){(int)fps, 1};
  ctx->gop_size = GOP;
  ctx->max_b_frames = 0;
  ctx->profile = AV_PROFILE_H264_CONSTRAINED_BASELINE;
  // frame threads would hold as many pictures back as there are threads.
  ctx->thread_type = FF_THREAD_SLICE;
  ctx->thread_count = threads;
  ctx->slices = threads;
  // what frame_to_i420 writes.
  ctx->color_range = AVCOL_RANGE_MPEG;
  ctx->colorspace = AVCOL_SPC_SMPTE170M;
  ctx->color_primaries = AVCOL_PRI_SMPTE170M;
  ctx->color_trc = AVCOL_TRC_SMPTE170M;
  set_rate(ctx, bitrate);

  // x264 reads its profile from its own option and knows no constrained one
  // in the context: left alone it writes high, which openh264 decodes a
  // picture late.
  if (strcmp(codec->name, "libx264") == 0) {
    av_opt_set(ctx->priv_data, "profile", "baseline", 0);
  }

  // each encoder takes its own and leaves the others in the dictionary.
  av_dict_set(&options, "preset", "veryfast", 0);
  av_dict_set(&options, "tune", "zerolatency", 0);
  av_dict_set(&options, "forced-idr", "1", 0);
  av_dict_set(&options, "sc_threshold", "0", 0);
  av_dict_set(&options, "rc_mode", "bitrate", 0);
  // openh264 may skip pictures to hold the bitrate, which a screen takes
  // better than blurred text.
  av_dict_set(&options, "allow_skip_frames", enc->how.screen ? "1" : "0", 0);

  int opened = avcodec_open2(ctx, codec, &options);

  av_dict_free(&options);

  if (opened < 0) {
    avcodec_free_context(&ctx);
    return nullptr;
  }

  return ctx;
}

// opens the encoder it had, or the best the machine has.
static bool open_encoder(VideoEncoder *enc, uint32_t bitrate) {
  for (int wanted = 0; wanted < 3 && enc->ctx == nullptr; wanted++) {
    const AVCodec *codec;

    for (void *at = nullptr;
         enc->ctx == nullptr && (codec = av_codec_iterate(&at)) != nullptr;) {
      if (enc->codec != nullptr ? codec == enc->codec : rank(codec) == wanted) {
        enc->ctx = open_with(enc, codec, bitrate);
      }
    }
  }

  if (enc->ctx == nullptr) {
    return false;
  }

  enc->codec = enc->ctx->codec;
  // x264 is told of another bitrate as it goes, the others only read it
  // when they open.
  enc->live = strcmp(enc->codec->name, "libx264") == 0;
  enc->opened = bitrate;

  if (enc->ctx->extradata_size > 0) {
    keep_sets(enc, enc->ctx->extradata, (size_t)enc->ctx->extradata_size);
  }

  return true;
}

// hands a picture over as the header promises it: every nal behind
// 00 00 00 01, where x264 writes the short start code inside a picture, and
// the parameter sets before a keyframe that came without.
static void deliver(VideoEncoder *enc, const AVPacket *pkt) {
  const uint8_t *data = pkt->data;
  size_t size = (size_t)pkt->size, at = 0, len, n = 0;
  bool idr = false, sets = false;

  for (const uint8_t *nal; (nal = next_nal(data, size, &at, &len));) {
    uint8_t type = len > 0 ? nal[0] & 31 : 0;

    idr = idr || type == NAL_IDR;
    sets = sets || type == NAL_SPS;
  }

  if (sets) {
    keep_sets(enc, data, size);
  }

  size_t need = size + size / 3 + enc->sets_len + 4;

  if (need > enc->out_cap) {
    uint8_t *grown = realloc(enc->out, need);

    if (grown == nullptr) {
      return;
    }

    enc->out = grown;
    enc->out_cap = need;
  }

  if (idr && !sets && enc->sets_len > 0) {
    memcpy(enc->out, enc->sets, enc->sets_len);
    n = enc->sets_len;
  }

  at = 0;

  for (const uint8_t *nal; (nal = next_nal(data, size, &at, &len));) {
    if (len > 0) {
      memcpy(enc->out + n, (uint8_t[]){0, 0, 0, 1}, 4);
      memcpy(enc->out + n + 4, nal, len);
      n += 4 + len;
    }
  }

  if (n > 0) {
    enc->e.encoded(enc->e.ctx, enc->out, n,
                   enc->times[(uint64_t)pkt->pts % TIMES], idr);
  }
}

static void receive(VideoEncoder *enc) {
  while (avcodec_receive_packet(enc->ctx, enc->pkt) >= 0) {
    deliver(enc, enc->pkt);
    av_packet_unref(enc->pkt);
  }
}

// what the encoder still holds comes out.
static void drain(VideoEncoder *enc) {
  if (enc->ctx != nullptr && avcodec_send_frame(enc->ctx, nullptr) >= 0) {
    receive(enc);
  }
}

static void follow_bitrate(VideoEncoder *enc, bool keyframe) {
  uint32_t wanted = atomic_load(&enc->bitrate);

  if (wanted == enc->opened && enc->ctx != nullptr) {
    return;
  }

  // x264 reads these again at every frame.
  if (enc->ctx != nullptr && enc->live) {
    set_rate(enc->ctx, wanted);
    enc->opened = wanted;
    return;
  }

  // an encoder opened again starts with a keyframe: it waits for one that
  // is asked for anyway.
  if (enc->ctx != nullptr && !keyframe) {
    return;
  }

  drain(enc);
  avcodec_free_context(&enc->ctx);

  if (!open_encoder(enc, wanted)) {
    fprintf(stderr, "quarrel: the video encoder did not open again\n");
  }
}

static void encode(VideoEncoder *enc, const Held *h) {
  uint32_t wide = enc->how.width, tall = enc->how.height;
  AVFrame *frame = enc->frame;

  follow_bitrate(enc, h->keyframe);

  if (enc->ctx == nullptr || av_frame_make_writable(frame) < 0 ||
      !frame_to_i420(&h->f, enc->i420, wide, tall)) {
    return;
  }

  const uint8_t *u = enc->i420 + (size_t)wide * tall;
  const uint8_t *v = u + (size_t)(wide / 2) * (tall / 2);

  av_image_copy_plane(frame->data[0], frame->linesize[0], enc->i420, (int)wide,
                      (int)wide, (int)tall);
  av_image_copy_plane(frame->data[1], frame->linesize[1], u, (int)wide / 2,
                      (int)wide / 2, (int)tall / 2);
  av_image_copy_plane(frame->data[2], frame->linesize[2], v, (int)wide / 2,
                      (int)wide / 2, (int)tall / 2);

  frame->pts = enc->count;
  frame->pict_type = h->keyframe ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_NONE;
  enc->times[(uint64_t)enc->count % TIMES] = h->f.time;
  enc->count++;

  int sent = avcodec_send_frame(enc->ctx, frame);

  if (sent < 0) {
    complain("a picture was not encoded", sent);
    return;
  }

  receive(enc);
}

static void *encoder_thread(void *arg) {
  VideoEncoder *enc = arg;

  for (;;) {
    pthread_mutex_lock(&enc->lock);

    while (!enc->full && !enc->stop) {
      pthread_cond_wait(&enc->wake, &enc->lock);
    }

    // the frame that waited when the encoder was freed is still encoded.
    if (!enc->full) {
      pthread_mutex_unlock(&enc->lock);
      break;
    }

    Held swap = enc->taken;

    enc->taken = enc->waiting;
    enc->waiting = swap;
    enc->full = false;
    pthread_mutex_unlock(&enc->lock);

    encode(enc, &enc->taken);
  }

  drain(enc);
  return nullptr;
}

static void encoder_drop(VideoEncoder *enc) {
  avcodec_free_context(&enc->ctx);
  av_frame_free(&enc->frame);
  av_packet_free(&enc->pkt);
  pthread_mutex_destroy(&enc->lock);
  pthread_cond_destroy(&enc->wake);
  free(enc->waiting.bytes);
  free(enc->taken.bytes);
  free(enc->i420);
  free(enc->out);
  free(enc->sets);
  free(enc);
}

VideoEncoder *video_encoder_new(const VideoEncoding *how,
                                const VideoEncoderEvents *e) {
  if (how->width < 2 || how->height < 2 || (how->width | how->height) & 1 ||
      how->bitrate == 0) {
    return nullptr;
  }

  VideoEncoder *enc = calloc(1, sizeof *enc);

  if (enc == nullptr) {
    return nullptr;
  }

  quiet();
  enc->how = *how;
  enc->how.fps = how->fps > 0 ? how->fps : 30;
  enc->e = *e;
  atomic_store(&enc->bitrate, how->bitrate);
  pthread_mutex_init(&enc->lock, nullptr);
  pthread_cond_init(&enc->wake, nullptr);

  enc->frame = av_frame_alloc();
  enc->pkt = av_packet_alloc();
  enc->i420 = malloc(frame_i420_size(how->width, how->height));

  bool ready =
    enc->frame != nullptr && enc->pkt != nullptr && enc->i420 != nullptr;

  if (ready) {
    enc->frame->format = AV_PIX_FMT_YUV420P;
    enc->frame->width = (int)how->width;
    enc->frame->height = (int)how->height;
    ready = av_frame_get_buffer(enc->frame, 0) >= 0 &&
            open_encoder(enc, how->bitrate);
  }

  if (!ready ||
      pthread_create(&enc->thread, nullptr, encoder_thread, enc) != 0) {
    encoder_drop(enc);
    return nullptr;
  }

  return enc;
}

void video_encoder_push(VideoEncoder *enc, const VideoFrame *f, bool keyframe) {
  pthread_mutex_lock(&enc->lock);

  // the thread is a whole picture behind: this one is dropped.
  if (enc->full || !hold(&enc->waiting, f, keyframe || enc->owed)) {
    enc->owed = enc->owed || keyframe;
  }
  else {
    enc->owed = false;
    enc->full = true;
    pthread_cond_signal(&enc->wake);
  }

  pthread_mutex_unlock(&enc->lock);
}

void video_encoder_set_bitrate(VideoEncoder *enc, uint32_t bitrate) {
  if (bitrate > 0) {
    atomic_store(&enc->bitrate, bitrate);
  }
}

void video_encoder_free(VideoEncoder *enc) {
  if (enc == nullptr) {
    return;
  }

  pthread_mutex_lock(&enc->lock);
  enc->stop = true;
  pthread_cond_signal(&enc->wake);
  pthread_mutex_unlock(&enc->lock);
  pthread_join(enc->thread, nullptr);
  encoder_drop(enc);
}

/* ========================================================================== */
/* the decoder.                                                               */
/* ========================================================================== */

struct VideoDecoder {
  VideoDecoderEvents e;

  pthread_t thread;
  pthread_mutex_t lock;
  pthread_cond_t wake;
  // with the lock held: the pictures to decode, in a ring, each flagged as
  // a keyframe when it is one. `lost` until a keyframe comes: the stream
  // is new, or a picture of it failed.
  AVPacket *queue[QUEUE_MOST];
  size_t head, len;
  bool lost, stop;

  // the thread's own.
  AVCodecContext *ctx;
  AVFrame *frame;
};

static AVCodecContext *open_decoder(void) {
  // libavcodec's own decoder first, then whatever else runs on the cpu.
  for (int wanted = 0; wanted < 2; wanted++) {
    const AVCodec *codec;

    for (void *at = nullptr; (codec = av_codec_iterate(&at)) != nullptr;) {
      if (!av_codec_is_decoder(codec) || codec->id != AV_CODEC_ID_H264 ||
          (codec->capabilities &
           (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_HYBRID)) ||
          (strcmp(codec->name, "h264") == 0) != (wanted == 0)) {
        continue;
      }

      AVCodecContext *ctx = avcodec_alloc_context3(codec);

      if (ctx == nullptr) {
        return nullptr;
      }

      // every picture comes out as it goes in: none is held back for
      // another thread or for a reordering no call has.
      ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
      ctx->thread_type = FF_THREAD_SLICE;
      ctx->thread_count = 1;

      if (avcodec_open2(ctx, codec, nullptr) >= 0) {
        return ctx;
      }

      avcodec_free_context(&ctx);
    }
  }

  return nullptr;
}

static void show(VideoDecoder *d, const AVFrame *f) {
  VideoFrame out = {
    .width = (uint32_t)f->width,
    .height = (uint32_t)f->height,
    .bt709 = f->colorspace == AVCOL_SPC_BT709,
    .full_range = f->color_range == AVCOL_RANGE_JPEG,
    .time = (uint64_t)f->pts,
  };
  int planes = 3;

  switch (f->format) {
    case AV_PIX_FMT_YUVJ420P:
      out.full_range = true;
      [[fallthrough]];
    case AV_PIX_FMT_YUV420P:
      out.format = FRAME_I420;
      break;
    case AV_PIX_FMT_NV12:
      out.format = FRAME_NV12;
      planes = 2;
      break;
    // no client of discord sends anything else.
    default:
      return;
  }

  for (int i = 0; i < planes; i++) {
    if (f->data[i] == nullptr || f->linesize[i] <= 0) {
      return;
    }

    out.planes[i] = f->data[i];
    out.strides[i] = (uint32_t)f->linesize[i];
  }

  d->e.decoded(d->e.ctx, &out);
}

static bool decode(VideoDecoder *d, const AVPacket *pkt) {
  if (avcodec_send_packet(d->ctx, pkt) < 0) {
    return false;
  }

  for (;;) {
    int got = avcodec_receive_frame(d->ctx, d->frame);

    if (got == AVERROR(EAGAIN) || got == AVERROR_EOF) {
      return true;
    }

    if (got < 0) {
      return false;
    }

    // a picture patched up from the ones around it is not shown: the
    // stream freezes until its next keyframe, as discord's own does.
    bool whole = d->frame->decode_error_flags == 0 &&
                 !(d->frame->flags & AV_FRAME_FLAG_CORRUPT);

    if (whole) {
      show(d, d->frame);
    }

    av_frame_unref(d->frame);

    if (!whole) {
      return false;
    }
  }
}

static AVPacket *pop(VideoDecoder *d) {
  AVPacket *pkt = d->queue[d->head];

  d->head = (d->head + 1) % QUEUE_MOST;
  d->len--;
  return pkt;
}

// with the lock held: what waits is of no use until a keyframe. whether
// one waits already.
static bool skip_to_keyframe(VideoDecoder *d) {
  while (d->len > 0 && !(d->queue[d->head]->flags & AV_PKT_FLAG_KEY)) {
    AVPacket *pkt = pop(d);

    av_packet_free(&pkt);
  }

  return d->len > 0;
}

static void *decoder_thread(void *arg) {
  VideoDecoder *d = arg;

  for (;;) {
    pthread_mutex_lock(&d->lock);

    while (d->len == 0 && !d->stop) {
      pthread_cond_wait(&d->wake, &d->lock);
    }

    if (d->stop) {
      pthread_mutex_unlock(&d->lock);
      return nullptr;
    }

    AVPacket *pkt = pop(d);

    pthread_mutex_unlock(&d->lock);

    bool ok = decode(d, pkt);

    av_packet_free(&pkt);

    if (ok) {
      continue;
    }

    avcodec_flush_buffers(d->ctx);
    pthread_mutex_lock(&d->lock);
    d->lost = !skip_to_keyframe(d);

    bool ask = d->lost && !d->stop;

    pthread_mutex_unlock(&d->lock);

    if (ask && d->e.failed != nullptr) {
      d->e.failed(d->e.ctx);
    }
  }
}

static void decoder_drop(VideoDecoder *d) {
  while (d->len > 0) {
    AVPacket *pkt = pop(d);

    av_packet_free(&pkt);
  }

  avcodec_free_context(&d->ctx);
  av_frame_free(&d->frame);
  pthread_mutex_destroy(&d->lock);
  pthread_cond_destroy(&d->wake);
  free(d);
}

VideoDecoder *video_decoder_new(const VideoDecoderEvents *e) {
  VideoDecoder *d = calloc(1, sizeof *d);

  if (d == nullptr) {
    return nullptr;
  }

  quiet();
  d->e = *e;
  d->lost = true;
  pthread_mutex_init(&d->lock, nullptr);
  pthread_cond_init(&d->wake, nullptr);
  d->frame = av_frame_alloc();
  d->ctx = d->frame != nullptr ? open_decoder() : nullptr;

  if (d->ctx == nullptr ||
      pthread_create(&d->thread, nullptr, decoder_thread, d) != 0) {
    decoder_drop(d);
    return nullptr;
  }

  return d;
}

bool video_decoder_push(VideoDecoder *d, const uint8_t *data, size_t len,
                        uint64_t time) {
  size_t at = 0, nal_len;
  bool keyframe = false;

  for (const uint8_t *nal; (nal = next_nal(data, len, &at, &nal_len));) {
    uint8_t type = nal_len > 0 ? nal[0] & 31 : 0;

    keyframe = keyframe || type == NAL_IDR || type == NAL_SPS;
  }

  AVPacket *pkt = av_packet_alloc();

  if (pkt == nullptr || len > INT32_MAX || av_new_packet(pkt, (int)len) < 0) {
    av_packet_free(&pkt);
    return false;
  }

  memcpy(pkt->data, data, len);
  pkt->pts = (int64_t)time;
  pkt->flags |= keyframe ? AV_PKT_FLAG_KEY : 0;

  pthread_mutex_lock(&d->lock);

  // the thread fell too far behind to ever catch up.
  if (d->len == QUEUE_MOST) {
    while (d->len > 0) {
      AVPacket *old = pop(d);

      av_packet_free(&old);
    }

    d->lost = true;
  }

  bool taken = keyframe || !d->lost;

  if (taken) {
    d->lost = false;
    d->queue[(d->head + d->len++) % QUEUE_MOST] = pkt;
    pthread_cond_signal(&d->wake);
  }

  pthread_mutex_unlock(&d->lock);

  if (!taken) {
    av_packet_free(&pkt);
  }

  return taken;
}

void video_decoder_free(VideoDecoder *d) {
  if (d == nullptr) {
    return;
  }

  pthread_mutex_lock(&d->lock);
  d->stop = true;
  pthread_cond_signal(&d->wake);
  pthread_mutex_unlock(&d->lock);
  pthread_join(d->thread, nullptr);
  decoder_drop(d);
}
