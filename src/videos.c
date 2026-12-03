#include "videos.h"

#include <cilent/curl.h>
#include <cilent/reader.h>
#include <opus.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// an ogg opus file at most this large is decoded here, whole, into a wav:
// a voice message is one, and no system but linux with gstreamer's ogg
// plugin plays them. its sound decoded takes this much at most.
constexpr uint64_t OGG_MOST = 16u << 20;
constexpr size_t WAV_MOST = 128u << 20;
constexpr size_t WAV_HEADER = 44;
// the longest an opus packet decodes to, 120 ms at 48 kHz.
constexpr int OPUS_FRAME_MOST = 5760;

typedef struct {
  cilent_reader *reader;
  // the wav an ogg opus file became, null for any other file. set once the
  // length is known, before any read.
  _Atomic(uint8_t *) wav;
  size_t wav_len;
} VideoFile;

static void *open_video(void *, const char *url) {
  if (strncmp(url, "https://", 8) != 0 && strncmp(url, "http://", 7) != 0) {
    return nullptr;
  }

  VideoFile *f = calloc(1, sizeof *f);

  f->reader = cilent_reader_new(
    cilent_curl, &(cilent_request){
                   .url = url,
                   .follow_redirects = true,
                   .connect_timeout_ms = 15000,
                   .protocols = CILENT_PROTOCOL_HTTPS | CILENT_PROTOCOL_HTTP,
                 });

  if (f->reader == nullptr) {
    free(f);
    return nullptr;
  }

  return f;
}

/* ========================================================================== */
/* ogg opus to wav, as rfc 7845 lays out the file: pages of segments that     */
/* make packets, a head, tags, then the sound.                                */
/* ========================================================================== */

static uint16_t le16(const uint8_t *p) {
  return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t le32(const uint8_t *p) {
  return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16;
}

static uint64_t le64(const uint8_t *p) {
  return (uint64_t)le32(p) | (uint64_t)le32(p + 4) << 32;
}

static void put16(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v) {
  put16(p, v);
  put16(p + 2, v >> 16);
}

// the first page of an ogg file whose first packet is an opus head.
static bool is_ogg_opus(const uint8_t *b, size_t n) {
  return n >= 28 && !memcmp(b, "OggS", 4) && n >= 27u + b[26] + 8 &&
         !memcmp(b + 27 + b[26], "OpusHead", 8);
}

typedef struct {
  OpusDecoder *decoder;
  int channels;
  uint32_t skip;
  size_t packets;
  // the wav being made: its header, then what was decoded, interleaved,
  // `frames` samples of each channel.
  uint8_t *wav;
  size_t frames, cap;
  bool broken;
} Opus;

static void opus_packet(Opus *o, const uint8_t *p, size_t len) {
  size_t at = o->packets++;

  if (at == 0) {
    // one or two channels, family 0: the rest are surround, left to the
    // system.
    if (len < 19 || memcmp(p, "OpusHead", 8) || p[18] != 0 || p[9] < 1 ||
        p[9] > 2) {
      o->broken = true;
      return;
    }

    int err = 0;

    o->channels = p[9];
    o->skip = le16(p + 10);
    o->decoder = opus_decoder_create(48000, o->channels, &err);
    o->broken = err != OPUS_OK;

    if (!o->broken) {
      opus_decoder_ctl(o->decoder, OPUS_SET_GAIN((int16_t)le16(p + 16)));
    }

    return;
  }

  // the tags.
  if (at == 1) {
    return;
  }

  size_t block = (size_t)o->channels * sizeof(int16_t);
  size_t need = WAV_HEADER + (o->frames + OPUS_FRAME_MOST) * block;

  if (need > WAV_MOST) {
    o->broken = true;
    return;
  }

  if (need > o->cap) {
    o->cap = need * 2 < WAV_MOST ? need * 2 : WAV_MOST;
    o->wav = realloc(o->wav, o->cap);
  }

  int got = opus_decode(o->decoder, p, (opus_int32)len,
                        (int16_t *)(o->wav + WAV_HEADER + o->frames * block),
                        OPUS_FRAME_MOST, 0);

  // a damaged packet is skipped, as players do.
  o->frames += got > 0 ? (size_t)got : 0;
}

// the wav of the first stream of an ogg opus file, from malloc. null when
// it is not one this reads.
static uint8_t *ogg_opus_wav(const uint8_t *b, size_t n, size_t *len) {
  Opus o = {};
  uint8_t *packet = nullptr;
  size_t plen = 0, pcap = 0;
  uint32_t serial = 0;
  uint64_t granule = 0;
  bool first = true;

  for (size_t at = 0; !o.broken && at + 27 <= n;) {
    const uint8_t *page = b + at;
    size_t segments = page[26], body = 0;

    if (memcmp(page, "OggS", 4) || at + 27 + segments > n) {
      break;
    }

    for (size_t i = 0; i < segments; i++) {
      body += page[27 + i];
    }

    if (at + 27 + segments + body > n) {
      break;
    }

    const uint8_t *data = page + 27 + segments;

    at += 27 + segments + body;
    serial = first ? le32(page + 14) : serial;
    first = false;

    if (le32(page + 14) != serial) {
      continue;
    }

    // a page that ends no packet says -1.
    if (le64(page + 6) != UINT64_MAX) {
      granule = le64(page + 6);
    }

    // a packet cut off by a lost page is dropped.
    if ((page[5] & 1) == 0) {
      plen = 0;
    }

    for (size_t i = 0; i < segments && !o.broken; i++) {
      size_t lace = page[27 + i];

      if (plen + lace > pcap) {
        pcap = (plen + lace) * 2;
        packet = realloc(packet, pcap);
      }

      memcpy(packet + plen, data, lace);
      plen += lace;
      data += lace;

      if (lace < 255) {
        opus_packet(&o, packet, plen);
        plen = 0;
      }
    }
  }

  free(packet);

  if (o.decoder) {
    opus_decoder_destroy(o.decoder);
  }

  // the decoder's first samples are its start, and the last page says where
  // the sound ends within its last packet.
  size_t frames = o.frames > o.skip ? o.frames - o.skip : 0;

  if (granule > o.skip && granule - o.skip < frames) {
    frames = (size_t)(granule - o.skip);
  }

  if (o.broken || frames == 0) {
    free(o.wav);
    return nullptr;
  }

  uint32_t block = (uint32_t)o.channels * 2;
  uint32_t bytes = (uint32_t)(frames * block);
  uint8_t *wav = o.wav;

  // little endian samples, as every machine quarrel runs on keeps them.
  memmove(wav + WAV_HEADER, wav + WAV_HEADER + (size_t)o.skip * block, bytes);
  wav = realloc(wav, WAV_HEADER + bytes);

  memcpy(wav, "RIFF", 4);
  put32(wav + 4, 36 + bytes);
  memcpy(wav + 8, "WAVEfmt ", 8);
  put32(wav + 16, 16);
  put16(wav + 20, 1);
  put16(wav + 22, (uint32_t)o.channels);
  put32(wav + 24, 48000);
  put32(wav + 28, 48000 * block);
  put16(wav + 32, block);
  put16(wav + 34, 16);
  memcpy(wav + 36, "data", 4);
  put32(wav + 40, bytes);
  *len = WAV_HEADER + bytes;
  return wav;
}

// the whole of a file of `len` bytes, from malloc. null when the reads failed.
static uint8_t *read_whole(cilent_reader *r, uint64_t len) {
  uint8_t *all = malloc(len ? len : 1);

  for (uint64_t at = 0; at < len;) {
    size_t got = 0;

    if (cilent_reader_read(r, at, all + at, len - at, &got) != CILENT_OK ||
        got == 0) {
      free(all);
      return nullptr;
    }

    at += got;
  }

  return all;
}

/* ========================================================================== */
/* the source.                                                                */
/* ========================================================================== */

static bool describe_video(void *, void *file, uint64_t *size,
                           char type[static CIVUE_VIDEO_TYPE_MAX]) {
  VideoFile *f = file;
  const char *got = nullptr;

  if (cilent_reader_open(f->reader, size, &got) != CILENT_OK) {
    return false;
  }

  if (got != nullptr) {
    strncpy(type, got, CIVUE_VIDEO_TYPE_MAX - 1);
    type[CIVUE_VIDEO_TYPE_MAX - 1] = '\0';
  }

  uint8_t head[64];
  size_t n = 0;

  if (*size < 64 || *size > OGG_MOST ||
      cilent_reader_read(f->reader, 0, head, sizeof head, &n) != CILENT_OK ||
      !is_ogg_opus(head, n)) {
    return true;
  }

  uint8_t *ogg = read_whole(f->reader, *size);

  if (ogg == nullptr) {
    return false;
  }

  size_t len = 0;
  uint8_t *wav = ogg_opus_wav(ogg, *size, &len);

  free(ogg);

  // what this cannot read may still play elsewhere.
  if (wav != nullptr) {
    f->wav_len = len;
    atomic_store_explicit(&f->wav, wav, memory_order_release);
    *size = len;
    strcpy(type, "audio/wav");
  }

  return true;
}

static int64_t read_video(void *, void *file, uint64_t offset, void *out,
                          size_t len) {
  VideoFile *f = file;
  uint8_t *wav = atomic_load_explicit(&f->wav, memory_order_acquire);
  size_t got = 0;

  if (wav != nullptr) {
    if (offset >= f->wav_len) {
      return 0;
    }

    got = f->wav_len - (size_t)offset < len ? f->wav_len - (size_t)offset : len;
    memcpy(out, wav + offset, got);
    return (int64_t)got;
  }

  if (cilent_reader_read(f->reader, offset, out, len, &got) != CILENT_OK) {
    return -1;
  }

  return (int64_t)got;
}

static uint64_t held_video(void *, void *file, uint64_t offset) {
  VideoFile *f = file;

  if (atomic_load_explicit(&f->wav, memory_order_acquire) != nullptr) {
    return f->wav_len;
  }

  return cilent_reader_held(f->reader, offset);
}

static void stop_video(void *, void *file) {
  cilent_reader_stop(((VideoFile *)file)->reader);
}

static void close_video(void *, void *file) {
  VideoFile *f = file;

  cilent_reader_free(f->reader);
  free(atomic_load(&f->wav));
  free(f);
}

const civue_video_source *videos_source(void) {
  static const civue_video_source source = {
    .open = open_video,
    .describe = describe_video,
    .read = read_video,
    .held = held_video,
    .stop = stop_video,
    .close = close_video,
  };

  return &source;
}
