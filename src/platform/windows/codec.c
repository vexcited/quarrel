#include <initguid.h>
#include <windows.h>

#include <codecapi.h>
#include <icodecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <math.h>
#include <stdatomic.h>
#include <stdcountof.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "voice/codec.h"

/* ========================================================================== */
/* h.264 through the transforms of media foundation that run on the cpu,      */
/* microsoft's own, which every windows has. they answer in the call that     */
/* feeds them: a picture is encoded or decoded inside its push, on the thread */
/* that pushes. the encoders of the graphics cards are transforms of another  */
/* kind, driven by events, and are left alone.                                */
/* ========================================================================== */

enum : uint8_t {
  NAL_SLICE = 1,
  NAL_IDR = 5,
  NAL_SPS = 7,
  NAL_PPS = 8,
  NAL_DELIMITER = 9,
  NAL_FILLER = 12,
};

// the kind of a slice whose blocks lean on no other picture, of the five.
constexpr uint32_t SLICE_INTRA = 2;

static const uint8_t START[] = {0, 0, 0, 1};

// what the transforms are told, which the header names for c++ alone.
#define CODEC_GUID(name, ...) DEFINE_GUID(name, __VA_ARGS__)

CODEC_GUID(RATE_CONTROL, STATIC_CODECAPI_AVEncCommonRateControlMode);
CODEC_GUID(QUANTIZER, STATIC_CODECAPI_AVEncVideoEncodeQP);
CODEC_GUID(B_PICTURES, STATIC_CODECAPI_AVEncMPVDefaultBPictureCount);
CODEC_GUID(GOP_SIZE, STATIC_CODECAPI_AVEncMPVGOPSize);
CODEC_GUID(FORCE_KEYFRAME, STATIC_CODECAPI_AVEncVideoForceKeyFrame);
CODEC_GUID(LOW_LATENCY, STATIC_CODECAPI_AVLowLatencyMode);

// the transforms count time in hundreds of nanoseconds.
constexpr LONGLONG SECOND = 10'000'000;
// the pictures whose times are kept while a transform holds them.
constexpr size_t HELD_MOST = 32;

static bool started;

static BOOL CALLBACK start_media(PINIT_ONCE, void *, void **) {
  CO_MTA_USAGE_COOKIE cookie;

  // a thread that never chose how it takes com is then let in, whichever
  // pushes.
  started = SUCCEEDED(CoIncrementMTAUsage(&cookie)) &&
            SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET));
  return true;
}

static bool media(void) {
  static INIT_ONCE once = INIT_ONCE_STATIC_INIT;

  InitOnceExecuteOnce(&once, start_media, nullptr, nullptr);
  return started;
}

typedef struct {
  uint8_t *v;
  size_t len, cap;
} Bytes;

static bool put(Bytes *b, const uint8_t *data, size_t n) {
  if (b->len + n > b->cap) {
    size_t cap = (b->len + n) * 2;
    uint8_t *grown = realloc(b->v, cap);

    if (grown == nullptr) {
      return false;
    }

    b->v = grown;
    b->cap = cap;
  }

  memcpy(b->v + b->len, data, n);
  b->len += n;
  return true;
}

// a sample over one buffer of `cap` bytes.
static IMFSample *sample_of(DWORD cap, IMFMediaBuffer **buffer) {
  IMFSample *sample = nullptr;

  *buffer = nullptr;

  if (FAILED(MFCreateSample(&sample)) ||
      FAILED(MFCreateMemoryBuffer(cap, buffer)) ||
      FAILED(sample->lpVtbl->AddBuffer(sample, *buffer))) {
    if (*buffer != nullptr) {
      (*buffer)->lpVtbl->Release(*buffer);
      *buffer = nullptr;
    }

    if (sample != nullptr) {
      sample->lpVtbl->Release(sample);
    }

    return nullptr;
  }

  return sample;
}

// what a transform writes a picture to: its own sample, or one of ours of
// the size it asks for, used again for every picture.
typedef struct {
  IMFSample *sample;
  IMFMediaBuffer *buffer;
  bool provided;
} Output;

static void output_free(Output *o) {
  if (o->buffer != nullptr) {
    o->buffer->lpVtbl->Release(o->buffer);
  }

  if (o->sample != nullptr) {
    o->sample->lpVtbl->Release(o->sample);
  }

  *o = (Output){};
}

static HRESULT output_size(IMFTransform *mft, Output *o) {
  MFT_OUTPUT_STREAM_INFO info = {};
  HRESULT hr = mft->lpVtbl->GetOutputStreamInfo(mft, 0, &info);

  output_free(o);

  if (FAILED(hr)) {
    return hr;
  }

  o->provided = info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
                                MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES);

  if (!o->provided) {
    o->sample = sample_of(info.cbSize, &o->buffer);
  }

  return o->provided || o->sample != nullptr ? S_OK : E_OUTOFMEMORY;
}

// the next picture of a transform, to release. MF_E_TRANSFORM_NEED_MORE_INPUT
// when it has none.
static HRESULT output_next(IMFTransform *mft, Output *o, IMFSample **sample) {
  MFT_OUTPUT_DATA_BUFFER out = {.pSample = o->sample};
  DWORD status = 0;

  *sample = nullptr;

  if (o->buffer != nullptr) {
    o->buffer->lpVtbl->SetCurrentLength(o->buffer, 0);
  }

  HRESULT hr = mft->lpVtbl->ProcessOutput(mft, 0, 1, &out, &status);

  if (out.pEvents != nullptr) {
    out.pEvents->lpVtbl->Release(out.pEvents);
  }

  if (SUCCEEDED(hr) && out.pSample != nullptr) {
    *sample = out.pSample;

    if (out.pSample == o->sample) {
      out.pSample->lpVtbl->AddRef(out.pSample);
    }
  }
  else if (out.pSample != nullptr && out.pSample != o->sample) {
    out.pSample->lpVtbl->Release(out.pSample);
  }

  return SUCCEEDED(hr) && *sample == nullptr ? E_UNEXPECTED : hr;
}

// the times of the pictures a transform holds, by the time it knows each
// under: its own count, which only goes on, whatever the caller's are.
typedef struct {
  LONGLONG at[HELD_MOST];
  uint64_t time[HELD_MOST];
  size_t next;
} Times;

static void times_keep(Times *t, LONGLONG at, uint64_t time) {
  t->at[t->next] = at;
  t->time[t->next] = time;
  t->next = (t->next + 1) % HELD_MOST;
}

// the closest, a transform may round what it was told.
static uint64_t times_of(const Times *t, LONGLONG at) {
  LONGLONG closest = INT64_MAX;
  uint64_t time = 0;

  for (size_t i = 0; i < HELD_MOST; i++) {
    LONGLONG off = t->at[i] > at ? t->at[i] - at : at - t->at[i];

    if (off < closest) {
      closest = off;
      time = t->time[i];
    }
  }

  return time;
}

/* ========================================================================== */
/* annex b.                                                                   */
/* ========================================================================== */

static bool code_at(const uint8_t *data, size_t len, size_t i) {
  return i + 3 <= len && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1;
}

// the next nal unit from `*at` on, without the start code before it, long
// or short, nor the zeros after it. false at the end.
static bool next_nal(const uint8_t *data, size_t len, size_t *at,
                     const uint8_t **nal, size_t *size) {
  size_t start = *at;

  while (start < len && !code_at(data, len, start)) {
    start++;
  }

  if (start >= len) {
    return false;
  }

  start += 3;

  size_t end = start;

  while (end < len && !code_at(data, len, end)) {
    end++;
  }

  *at = end;

  while (end > start && data[end - 1] == 0) {
    end--;
  }

  *nal = data + start;
  *size = end - start;
  return true;
}

/* ========================================================================== */
/* the encoder.                                                               */
/* ========================================================================== */

// the encoder's own rate control does not follow a bitrate that changes
// while it runs: from the first change on it stays at its worst picture,
// whatever is asked. it is told a quantizer for each picture instead, chosen
// here from what the last ones weighed.
typedef struct {
  // the bits a picture of each kind would weigh at a quantizer of zero.
  double inter, intra;
  // the bits spent over what the time that passed allowed.
  double debt;
  // the quantizer of the picture being encoded, what came out of it, and
  // the quantizer of the last picture that leaned on another.
  uint32_t qp, held;
  size_t bits;
  bool keyframe;
  uint32_t fps;
  // the seconds between the last frames.
  double gaps[4];
  size_t gap;
} Rate;

// the best picture asked for, past which an eye tells no more, and the
// worst h.264 has.
constexpr double QP_BEST = 18, QP_WORST = 51;
// in seconds of the bitrate: over how long bits spent too early are taken
// back, how many may be kept for later, and the most a picture is meant to
// weigh, which is what a keyframe is given.
constexpr double REPAID = 0.5, SAVED = 0.25, PICTURE = 0.2;
// how much of a scene that got easier is believed at each picture. one that
// got harder is believed at once.
constexpr double EASED = 0.15;
// what pictures weigh for each pixel before any was seen, rather too much
// than too little.
constexpr double INTRA_GUESS = 16, INTER_GUESS = 1.5;

// six more halve a picture.
static double weight(uint32_t qp) {
  return exp2((double)qp / 6);
}

// how far apart frames come, over the last few: a camera's come unevenly,
// and what a picture may weigh is not to follow each gap. two short gaps in
// a row are frames that come faster from now on, a screen that moves again,
// and are believed at once: they are the mistake that costs.
static double rate_pace(Rate *r, double seconds) {
  size_t count = countof(r->gaps);
  double before = r->gaps[(r->gap + count - 1) % count], all = 0;

  r->gaps[r->gap] = seconds;
  r->gap = (r->gap + 1) % count;

  for (size_t i = 0; i < count; i++) {
    all += r->gaps[i];
  }

  return fmin(all / (double)count, fmax(seconds, before) * 2);
}

// the quantizer of a picture, where one comes every `seconds`.
static uint32_t rate_choose(const Rate *r, double bitrate, double seconds,
                            bool keyframe) {
  double budget = bitrate * seconds, most = bitrate * PICTURE;
  double target = budget - r->debt * fmin(seconds / REPAID, 1);

  target = keyframe ? most : fmin(fmax(target, budget / 8), most);

  double qp = 6 * log2(fmax(keyframe ? r->intra : r->inter, 1) / target);

  // a picture that sharpens pays for the whole of itself at once, so it
  // does a step at a time, one for each frame that went by, and a keyframe
  // is no sharper than what it follows.
  if (r->held > 0) {
    qp = fmax(qp, r->held - (keyframe ? 0 : fmax(round(seconds * r->fps), 1)));
  }

  return (uint32_t)lround(fmin(fmax(qp, QP_BEST), QP_WORST));
}

static void rate_learn(Rate *r, double bitrate, double seconds) {
  double weighed = (double)r->bits * weight(r->qp);

  if (r->keyframe) {
    r->intra = weighed;
  }
  else {
    r->inter += (weighed - r->inter) * (weighed > r->inter ? 1 : EASED);
    r->held = r->qp;
  }

  r->debt =
    fmax(r->debt + (double)r->bits - bitrate * seconds, -bitrate * SAVED);
}

struct VideoEncoder {
  VideoEncoderEvents e;
  IMFTransform *mft;
  ICodecAPI *api;
  uint32_t width, height, fps;
  // the one asked for, from any thread.
  atomic_uint wanted;
  uint32_t bitrate;
  Rate rate;
  Output out;
  Times times;
  LONGLONG last;
  // the frame at the encoder's size, a picture as it is handed over, and
  // the sps and the pps of the last keyframe.
  uint8_t *i420;
  Bytes packet, params;
};

static HRESULT set_number(ICodecAPI *api, const GUID *key, uint32_t value) {
  VARIANT v = {.vt = VT_UI4, .ulVal = value};

  return api->lpVtbl->SetValue(api, key, &v);
}

static HRESULT set_quantizer(ICodecAPI *api, uint32_t qp) {
  VARIANT v = {.vt = VT_UI8, .ullVal = qp};

  return api->lpVtbl->SetValue(api, &QUANTIZER, &v);
}

static HRESULT set_flag(ICodecAPI *api, const GUID *key, bool value) {
  VARIANT v = {.vt = VT_BOOL, .boolVal = value ? VARIANT_TRUE : VARIANT_FALSE};

  return api->lpVtbl->SetValue(api, key, &v);
}

static IMFMediaType *video_type(const GUID *format, uint32_t width,
                                uint32_t height, uint32_t fps) {
  IMFMediaType *type = nullptr;

  if (FAILED(MFCreateMediaType(&type))) {
    return nullptr;
  }

  type->lpVtbl->SetGUID(type, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
  type->lpVtbl->SetGUID(type, &MF_MT_SUBTYPE, format);
  type->lpVtbl->SetUINT64(type, &MF_MT_FRAME_SIZE,
                          (UINT64)width << 32 | height);
  type->lpVtbl->SetUINT64(type, &MF_MT_FRAME_RATE, (UINT64)fps << 32 | 1);
  type->lpVtbl->SetUINT64(type, &MF_MT_PIXEL_ASPECT_RATIO, (UINT64)1 << 32 | 1);
  type->lpVtbl->SetUINT32(type, &MF_MT_INTERLACE_MODE,
                          MFVideoInterlace_Progressive);
  return type;
}

static HRESULT encoder_types(VideoEncoder *enc) {
  // the simplest profile the encoder has.
  static const uint32_t PROFILES[] = {
    eAVEncH264VProfile_ConstrainedBase,
    eAVEncH264VProfile_Base,
    eAVEncH264VProfile_Main,
    eAVEncH264VProfile_High,
  };
  IMFTransform *mft = enc->mft;
  IMFMediaType *out =
    video_type(&MFVideoFormat_H264, enc->width, enc->height, enc->fps);
  IMFMediaType *in =
    video_type(&MFVideoFormat_NV12, enc->width, enc->height, enc->fps);
  HRESULT hr = out != nullptr && in != nullptr ? E_FAIL : E_OUTOFMEMORY;

  for (size_t i = 0; hr == E_FAIL && i < countof(PROFILES); i++) {
    out->lpVtbl->SetUINT32(out, &MF_MT_AVG_BITRATE, enc->bitrate);
    out->lpVtbl->SetUINT32(out, &MF_MT_MPEG2_PROFILE, PROFILES[i]);

    if (SUCCEEDED(mft->lpVtbl->SetOutputType(mft, 0, out, 0))) {
      hr = S_OK;
    }
  }

  // what frame_to_i420 writes.
  if (SUCCEEDED(hr)) {
    in->lpVtbl->SetUINT32(in, &MF_MT_VIDEO_NOMINAL_RANGE,
                          MFNominalRange_16_235);
    in->lpVtbl->SetUINT32(in, &MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT601);
    hr = mft->lpVtbl->SetInputType(mft, 0, in, 0);
  }

  if (out != nullptr) {
    out->lpVtbl->Release(out);
  }

  if (in != nullptr) {
    in->lpVtbl->Release(in);
  }

  return hr;
}

VideoEncoder *video_encoder_new(const VideoEncoding *how,
                                const VideoEncoderEvents *e) {
  VideoEncoder *enc = nullptr;

  if (!media() || how->width < 2 || how->height < 2 ||
      (how->width | how->height) & 1 ||
      (enc = calloc(1, sizeof *enc)) == nullptr) {
    return nullptr;
  }

  enc->e = *e;
  enc->width = how->width;
  enc->height = how->height;
  enc->fps = how->fps > 0 ? how->fps : 30;
  enc->bitrate = how->bitrate;
  atomic_init(&enc->wanted, how->bitrate);
  enc->i420 = malloc(frame_i420_size(how->width, how->height));

  HRESULT hr =
    enc->i420 != nullptr
      ? CoCreateInstance(&CLSID_MSH264EncoderMFT, nullptr, CLSCTX_INPROC_SERVER,
                         &IID_IMFTransform, (void **)&enc->mft)
      : E_OUTOFMEMORY;

  if (SUCCEEDED(hr)) {
    hr = enc->mft->lpVtbl->QueryInterface(enc->mft, &IID_ICodecAPI,
                                          (void **)&enc->api);
  }

  // no picture waits for the ones after it, each comes out as it went in,
  // at the quantizer it is given, and a keyframe only when asked for: one is
  // forced, none comes of itself. the first picture takes the quantizer told
  // here, whatever is told before it goes in.
  if (SUCCEEDED(hr)) {
    double pixels = (double)enc->width * enc->height;

    enc->rate.fps = enc->fps;

    for (size_t i = 0; i < countof(enc->rate.gaps); i++) {
      enc->rate.gaps[i] = 1.0 / enc->fps;
    }

    enc->rate.intra = pixels * INTRA_GUESS;
    enc->rate.inter = pixels * INTER_GUESS;
    enc->rate.qp = rate_choose(&enc->rate, enc->bitrate, 1.0 / enc->fps, true);
    set_number(enc->api, &RATE_CONTROL, eAVEncCommonRateControlMode_Quality);
    set_number(enc->api, &B_PICTURES, 0);
    set_number(enc->api, &GOP_SIZE, UINT32_MAX);
    hr = set_quantizer(enc->api, enc->rate.qp);
  }

  if (SUCCEEDED(hr)) {
    hr = set_flag(enc->api, &LOW_LATENCY, true);
  }

  if (SUCCEEDED(hr)) {
    hr = encoder_types(enc);
  }

  if (SUCCEEDED(hr)) {
    hr = output_size(enc->mft, &enc->out);
  }

  if (SUCCEEDED(hr)) {
    enc->mft->lpVtbl->ProcessMessage(enc->mft,
                                     MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    enc->mft->lpVtbl->ProcessMessage(enc->mft,
                                     MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
  }
  else {
    fprintf(stderr, "quarrel: the h.264 encoder failed: 0x%08lx\n",
            (unsigned long)hr);
    video_encoder_free(enc);
    enc = nullptr;
  }

  return enc;
}

// hands a picture over as the header says it: every nal behind the long
// start code, the sps and the pps before the slices of a keyframe, without
// what only a file wants.
static void emit(VideoEncoder *enc, const uint8_t *data, size_t len,
                 uint64_t time) {
  const uint8_t *nal = nullptr;
  size_t size = 0;
  uint32_t kinds = 0;

  for (size_t at = 0; next_nal(data, len, &at, &nal, &size);) {
    kinds |= size > 0 ? 1u << (nal[0] & 31) : 0;
  }

  bool keyframe = kinds & 1u << NAL_IDR, ok = true;

  enc->packet.len = 0;

  if (kinds & 1u << NAL_SPS) {
    enc->params.len = 0;
  }
  else if (keyframe) {
    ok = put(&enc->packet, enc->params.v, enc->params.len);
  }

  for (size_t at = 0; ok && next_nal(data, len, &at, &nal, &size);) {
    uint8_t kind = size > 0 ? nal[0] & 31 : NAL_FILLER;

    if (kind == NAL_DELIMITER || kind == NAL_FILLER) {
      continue;
    }

    ok = put(&enc->packet, START, sizeof START) && put(&enc->packet, nal, size);

    if (ok && (kind == NAL_SPS || kind == NAL_PPS)) {
      ok =
        put(&enc->params, START, sizeof START) && put(&enc->params, nal, size);
    }
  }

  if (ok && enc->packet.len > 0) {
    enc->rate.bits += enc->packet.len * 8;
    enc->rate.keyframe |= keyframe;
    enc->e.encoded(enc->e.ctx, enc->packet.v, enc->packet.len, time, keyframe);
  }
}

// what the encoder has ready.
static void encoder_drain(VideoEncoder *enc) {
  for (;;) {
    IMFSample *sample = nullptr;
    IMFMediaBuffer *buffer = nullptr;
    BYTE *data = nullptr;
    DWORD len = 0;
    LONGLONG at = 0;
    HRESULT hr = output_next(enc->mft, &enc->out, &sample);

    // the encoder changed its mind on what it writes, the first way it
    // offers is the one.
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
      IMFMediaType *type = nullptr;

      hr = enc->mft->lpVtbl->GetOutputAvailableType(enc->mft, 0, 0, &type);

      if (SUCCEEDED(hr)) {
        hr = enc->mft->lpVtbl->SetOutputType(enc->mft, 0, type, 0);
        type->lpVtbl->Release(type);
      }

      if (SUCCEEDED(hr) && SUCCEEDED(output_size(enc->mft, &enc->out))) {
        continue;
      }
    }

    if (FAILED(hr)) {
      return;
    }

    sample->lpVtbl->GetSampleTime(sample, &at);

    if (SUCCEEDED(sample->lpVtbl->ConvertToContiguousBuffer(sample, &buffer))) {
      if (SUCCEEDED(buffer->lpVtbl->Lock(buffer, &data, nullptr, &len))) {
        emit(enc, data, len, times_of(&enc->times, at));
        buffer->lpVtbl->Unlock(buffer);
      }

      buffer->lpVtbl->Release(buffer);
    }

    sample->lpVtbl->Release(sample);
  }
}

static bool same_as_encoded(const VideoEncoder *enc, const VideoFrame *f) {
  return f->format == FRAME_NV12 && f->width == enc->width &&
         f->height == enc->height && !f->mirrored && !f->bt709 &&
         !f->full_range && f->planes[0] != nullptr && f->planes[1] != nullptr;
}

// the frame as nv12 at the encoder's size, without padding.
static bool fill(VideoEncoder *enc, const VideoFrame *f, uint8_t *out) {
  uint32_t w = enc->width, h = enc->height;

  if (same_as_encoded(enc, f)) {
    for (uint32_t y = 0; y < h; y++) {
      memcpy(out + (size_t)y * w, f->planes[0] + (size_t)y * f->strides[0], w);
    }

    for (uint32_t y = 0; y < h / 2; y++) {
      memcpy(out + (size_t)(h + y) * w,
             f->planes[1] + (size_t)y * f->strides[1], w);
    }

    return true;
  }

  if (!frame_to_i420(f, enc->i420, w, h)) {
    return false;
  }

  size_t luma = (size_t)w * h, chroma = luma / 4;
  const uint8_t *u = enc->i420 + luma, *v = u + chroma;
  uint8_t *uv = out + luma;

  memcpy(out, enc->i420, luma);

  for (size_t i = 0; i < chroma; i++) {
    uv[i * 2] = u[i];
    uv[i * 2 + 1] = v[i];
  }

  return true;
}

// when a frame came: the bits are spread over the time that really passes,
// the frames of a still screen are far apart.
static LONGLONG now(void) {
  static LARGE_INTEGER frequency;
  LARGE_INTEGER ticks;

  if (frequency.QuadPart == 0) {
    QueryPerformanceFrequency(&frequency);
  }

  QueryPerformanceCounter(&ticks);
  return (LONGLONG)((double)ticks.QuadPart * (double)SECOND /
                    (double)frequency.QuadPart);
}

void video_encoder_push(VideoEncoder *enc, const VideoFrame *f, bool keyframe) {
  IMFMediaBuffer *buffer = nullptr;
  DWORD need = enc->width * enc->height * 3 / 2;
  IMFSample *sample = sample_of(need, &buffer);
  BYTE *data = nullptr;
  uint32_t wanted = atomic_load(&enc->wanted);
  bool filled = false;

  if (sample == nullptr) {
    return;
  }

  if (SUCCEEDED(buffer->lpVtbl->Lock(buffer, &data, nullptr, nullptr))) {
    filled = fill(enc, f, data);
    buffer->lpVtbl->Unlock(buffer);
    buffer->lpVtbl->SetCurrentLength(buffer, need);
  }

  if (filled) {
    LONGLONG at = now();
    bool first = enc->last == 0;
    // frames that come in a burst are not held to the instant between them.
    double apart = 1.0 / enc->fps, seconds = apart;

    if (at <= enc->last) {
      at = enc->last + 1;
    }

    if (!first) {
      seconds = (double)(at - enc->last) / (double)SECOND;
      seconds = fmin(fmax(seconds, apart / 4), 1);
    }

    if (wanted > 0) {
      enc->bitrate = wanted;
    }

    if (keyframe) {
      set_number(enc->api, &FORCE_KEYFRAME, 1);
    }

    if (!first) {
      double pace = rate_pace(&enc->rate, seconds);

      enc->rate.qp = rate_choose(&enc->rate, enc->bitrate, pace, keyframe);
      set_quantizer(enc->api, enc->rate.qp);
    }

    enc->rate.bits = 0;
    enc->rate.keyframe = false;
    sample->lpVtbl->SetSampleTime(sample, at);
    sample->lpVtbl->SetSampleDuration(sample, SECOND / enc->fps);

    HRESULT hr = enc->mft->lpVtbl->ProcessInput(enc->mft, 0, sample, 0);

    // full of pictures nobody took, which are taken now.
    if (hr == MF_E_NOTACCEPTING) {
      encoder_drain(enc);
      hr = enc->mft->lpVtbl->ProcessInput(enc->mft, 0, sample, 0);
    }

    if (SUCCEEDED(hr)) {
      enc->last = at;
      times_keep(&enc->times, at, f->time);
      encoder_drain(enc);
    }

    if (enc->rate.bits > 0) {
      rate_learn(&enc->rate, enc->bitrate, seconds);
    }
  }

  buffer->lpVtbl->Release(buffer);
  sample->lpVtbl->Release(sample);
}

void video_encoder_set_bitrate(VideoEncoder *enc, uint32_t bitrate) {
  atomic_store(&enc->wanted, bitrate);
}

void video_encoder_free(VideoEncoder *enc) {
  if (enc == nullptr) {
    return;
  }

  if (enc->api != nullptr) {
    enc->api->lpVtbl->Release(enc->api);
  }

  if (enc->mft != nullptr) {
    enc->mft->lpVtbl->Release(enc->mft);
  }

  output_free(&enc->out);
  free(enc->i420);
  free(enc->packet.v);
  free(enc->params.v);
  free(enc);
}

/* ========================================================================== */
/* the decoder.                                                               */
/* ========================================================================== */

// what a sequence parameter set says of the numbers its pictures carry.
typedef struct {
  bool known, gaps, fields, planes;
  uint8_t frame_bits;
} Sequence;

struct VideoDecoder {
  VideoDecoderEvents e;
  IMFTransform *mft;
  Output out;
  Times times;
  // how many pictures went in, each a tick after the last for the decoder.
  LONGLONG pushed;
  // what comes out: the rows the buffer holds, of which the picture is a
  // part, and how its yuv reads.
  uint32_t rows, stride, left, top, width, height;
  bool bt709, full_range;
  // the stream as it was told so far: its parameter sets, the sequence each
  // picture set names plus one, and the number of the last picture others
  // may lean on. it is followed from a keyframe until a picture is missing.
  Sequence sequences[32];
  uint8_t pictures[256];
  uint32_t last_number;
  bool followed;
};

/* ========================================================================== */
/* the decoder draws something out of any slice, one that leans on pictures  */
/* it never had too: what is missing is found here, by the numbers the        */
/* pictures of a stream count themselves with.                                */
/* ========================================================================== */

typedef struct {
  uint8_t v[128];
  size_t len, at;
  bool over;
} Bits;

// the start of a nal unit past its header, without the bytes that keep a
// start code from showing up in it.
static Bits bits_of(const uint8_t *nal, size_t size) {
  Bits b = {};

  for (size_t i = 1, zeros = 0; i < size && b.len < sizeof b.v; i++) {
    if (zeros >= 2 && nal[i] == 3) {
      zeros = 0;
      continue;
    }

    zeros = nal[i] == 0 ? zeros + 1 : 0;
    b.v[b.len++] = nal[i];
  }

  return b;
}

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

static int32_t take_signed(Bits *b) {
  uint32_t v = take_number(b);

  return v & 1 ? (int32_t)(v / 2 + 1) : -(int32_t)(v / 2);
}

static void skip_scaling(Bits *b, unsigned size) {
  int last = 8, next = 8;

  for (unsigned i = 0; i < size && !b->over; i++) {
    if (next != 0) {
      next = (last + take_signed(b) + 256) % 256;
    }

    last = next == 0 ? last : next;
  }
}

static void learn_sequence(VideoDecoder *d, const uint8_t *nal, size_t size) {
  Bits b = bits_of(nal, size);
  uint32_t profile = take(&b, 8);
  Sequence s = {};

  take(&b, 16);

  uint32_t id = take_number(&b);

  // the profiles past main say more before the numbers.
  if (profile == 100 || profile == 110 || profile == 122 || profile == 244 ||
      profile == 44 || profile == 83 || profile == 86 || profile == 118 ||
      profile == 128 || profile == 138 || profile == 139 || profile == 134 ||
      profile == 135) {
    uint32_t chroma = take_number(&b);

    s.planes = chroma == 3 && take(&b, 1);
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

  s.frame_bits = (uint8_t)(take_number(&b) + 4);

  switch (take_number(&b)) {
    case 0:
      take_number(&b);
      break;
    case 1:
      take(&b, 1);
      take_signed(&b);
      take_signed(&b);

      for (uint32_t n = take_number(&b); n > 0 && !b.over; n--) {
        take_signed(&b);
      }

      break;
    default:
      break;
  }

  take_number(&b);
  s.gaps = take(&b, 1);
  take_number(&b);
  take_number(&b);
  s.fields = !take(&b, 1);
  s.known = !b.over && s.frame_bits <= 16;

  if (id < countof(d->sequences)) {
    d->sequences[id] = s;
  }
}

static void learn_pictures(VideoDecoder *d, const uint8_t *nal, size_t size) {
  Bits b = bits_of(nal, size);
  uint32_t id = take_number(&b), sequence = take_number(&b);

  if (!b.over && id < countof(d->pictures)) {
    d->pictures[id] =
      sequence < countof(d->sequences) ? (uint8_t)(sequence + 1) : 0;
  }
}

// whether the decoder has what this picture leans on. a stream that says
// too little to tell is let through.
static bool follows(VideoDecoder *d, const uint8_t *data, size_t len) {
  const uint8_t *nal = nullptr;
  size_t size = 0;
  bool told = false;

  for (size_t at = 0; next_nal(data, len, &at, &nal, &size);) {
    uint8_t kind = size > 0 ? nal[0] & 31 : 0;

    if (kind == NAL_SPS) {
      learn_sequence(d, nal, size);
      told = true;
    }
    else if (kind == NAL_PPS) {
      learn_pictures(d, nal, size);
    }

    if (kind != NAL_SLICE && kind != NAL_IDR) {
      continue;
    }

    Bits b = bits_of(nal, size);

    take_number(&b);

    uint32_t type = take_number(&b) % 5, set = take_number(&b);
    uint8_t named = set < countof(d->pictures) ? d->pictures[set] : 0;
    const Sequence *s = named > 0 ? &d->sequences[named - 1] : nullptr;

    if (s == nullptr || !s->known) {
      return d->followed || kind == NAL_IDR;
    }

    if (s->planes) {
      take(&b, 2);
    }

    uint32_t number = take(&b, s->frame_bits);
    uint32_t next = (d->last_number + 1) & ((1u << s->frame_bits) - 1);
    // a keyframe, or the picture of intra slices some encoders send as
    // one, with the parameters before it.
    bool fresh = kind == NAL_IDR || (told && type == SLICE_INTRA);

    if (b.over || s->gaps || s->fields) {
      d->followed = d->followed || fresh;
      return d->followed;
    }

    if (fresh) {
      d->followed = true;
    }
    else if (!d->followed || number != next) {
      d->followed = false;
      return false;
    }

    // one no other leans on leaves the count where it was.
    if (nal[0] >> 5 != 0) {
      d->last_number = number;
    }

    return true;
  }

  return true;
}

// a tick of the decoder's own count of time, far enough from the next for
// whatever it rounds to.
constexpr LONGLONG TICK = SECOND / 30;

// takes the decoder's nv12, and reads what it says of the pictures: asked
// again whenever the stream changes its size.
static HRESULT decoder_output(VideoDecoder *d) {
  IMFTransform *mft = d->mft;
  IMFMediaType *type = nullptr;
  HRESULT hr = S_OK;

  for (DWORD i = 0;; i++) {
    GUID format = {};

    hr = mft->lpVtbl->GetOutputAvailableType(mft, 0, i, &type);

    if (FAILED(hr)) {
      return hr;
    }

    if (SUCCEEDED(type->lpVtbl->GetGUID(type, &MF_MT_SUBTYPE, &format)) &&
        IsEqualGUID(&format, &MFVideoFormat_NV12)) {
      break;
    }

    type->lpVtbl->Release(type);
  }

  hr = mft->lpVtbl->SetOutputType(mft, 0, type, 0);

  UINT64 size = 0;
  UINT32 stride = 0, range = 0, matrix = 0;
  MFVideoArea shown = {};

  type->lpVtbl->GetUINT64(type, &MF_MT_FRAME_SIZE, &size);
  type->lpVtbl->GetUINT32(type, &MF_MT_DEFAULT_STRIDE, &stride);
  type->lpVtbl->GetUINT32(type, &MF_MT_VIDEO_NOMINAL_RANGE, &range);
  type->lpVtbl->GetUINT32(type, &MF_MT_YUV_MATRIX, &matrix);

  d->rows = (uint32_t)size;
  d->stride = (int32_t)stride > 0 ? stride : (uint32_t)(size >> 32);
  d->left = 0;
  d->top = 0;
  d->width = (uint32_t)(size >> 32);
  d->height = (uint32_t)size;
  d->full_range = range == MFNominalRange_0_255;
  d->bt709 = matrix == MFVideoTransferMatrix_BT709;

  // the buffer is of whole macroblocks, the picture the part of it that is
  // shown.
  if (SUCCEEDED(type->lpVtbl->GetBlob(type, &MF_MT_MINIMUM_DISPLAY_APERTURE,
                                      (UINT8 *)&shown, sizeof shown,
                                      nullptr)) &&
      shown.Area.cx > 0 && shown.Area.cy > 0 && shown.OffsetX.value >= 0 &&
      shown.OffsetY.value >= 0 &&
      (uint32_t)(shown.OffsetX.value + shown.Area.cx) <= d->width &&
      (uint32_t)(shown.OffsetY.value + shown.Area.cy) <= d->height) {
    d->left = (uint32_t)shown.OffsetX.value & ~1u;
    d->top = (uint32_t)shown.OffsetY.value & ~1u;
    d->width = (uint32_t)shown.Area.cx;
    d->height = (uint32_t)shown.Area.cy;
  }

  type->lpVtbl->Release(type);
  return SUCCEEDED(hr) ? output_size(mft, &d->out) : hr;
}

VideoDecoder *video_decoder_new(const VideoDecoderEvents *e) {
  VideoDecoder *d = nullptr;
  IMFAttributes *attrs = nullptr;
  ICodecAPI *api = nullptr;
  IMFMediaType *in = nullptr;

  if (!media() || (d = calloc(1, sizeof *d)) == nullptr) {
    return nullptr;
  }

  d->e = *e;

  HRESULT hr =
    CoCreateInstance(&CLSID_MSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER,
                     &IID_IMFTransform, (void **)&d->mft);

  // a picture comes out as soon as it is decoded, not once the ones that
  // may be shown before it came.
  if (SUCCEEDED(hr) &&
      SUCCEEDED(d->mft->lpVtbl->GetAttributes(d->mft, &attrs))) {
    attrs->lpVtbl->SetUINT32(attrs, &LOW_LATENCY, true);
    attrs->lpVtbl->Release(attrs);
  }

  if (SUCCEEDED(hr) && SUCCEEDED(d->mft->lpVtbl->QueryInterface(
                         d->mft, &IID_ICodecAPI, (void **)&api))) {
    set_flag(api, &LOW_LATENCY, true);
    api->lpVtbl->Release(api);
  }

  if (SUCCEEDED(hr)) {
    hr = MFCreateMediaType(&in);
  }

  if (SUCCEEDED(hr)) {
    in->lpVtbl->SetGUID(in, &MF_MT_MAJOR_TYPE, &MFMediaType_Video);
    in->lpVtbl->SetGUID(in, &MF_MT_SUBTYPE, &MFVideoFormat_H264);
    hr = d->mft->lpVtbl->SetInputType(d->mft, 0, in, 0);
    in->lpVtbl->Release(in);
  }

  if (SUCCEEDED(hr)) {
    hr = decoder_output(d);
  }

  if (SUCCEEDED(hr)) {
    d->mft->lpVtbl->ProcessMessage(d->mft, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING,
                                   0);
    d->mft->lpVtbl->ProcessMessage(d->mft, MFT_MESSAGE_NOTIFY_START_OF_STREAM,
                                   0);
  }
  else {
    fprintf(stderr, "quarrel: the h.264 decoder failed: 0x%08lx\n",
            (unsigned long)hr);
    video_decoder_free(d);
    d = nullptr;
  }

  return d;
}

static void show(VideoDecoder *d, const uint8_t *top, uint32_t stride,
                 uint64_t time) {
  const uint8_t *chroma = top + (size_t)d->rows * stride;
  VideoFrame f = {
    .format = FRAME_NV12,
    .width = d->width,
    .height = d->height,
    .planes = {top + (size_t)d->top * stride + d->left,
               chroma + (size_t)(d->top / 2) * stride + d->left},
    .strides = {stride, stride},
    .bt709 = d->bt709,
    .full_range = d->full_range,
    .time = time,
  };

  d->e.decoded(d->e.ctx, &f);
}

static void decoded(VideoDecoder *d, IMFSample *sample) {
  IMFMediaBuffer *buffer = nullptr;
  IMF2DBuffer *flat = nullptr;
  BYTE *data = nullptr;
  LONG pitch = 0;
  DWORD len = 0;
  LONGLONG at = 0;

  sample->lpVtbl->GetSampleTime(sample, &at);

  if (FAILED(sample->lpVtbl->ConvertToContiguousBuffer(sample, &buffer))) {
    return;
  }

  uint64_t time = times_of(&d->times, at);
  size_t need = (size_t)d->rows * d->stride * 3 / 2;

  // a 2d buffer knows how far its rows are apart, a plain one is as the
  // format says.
  if (SUCCEEDED(buffer->lpVtbl->QueryInterface(buffer, &IID_IMF2DBuffer,
                                               (void **)&flat)) &&
      SUCCEEDED(flat->lpVtbl->Lock2D(flat, &data, &pitch))) {
    if (pitch >= (LONG)(d->left + d->width)) {
      show(d, data, (uint32_t)pitch, time);
    }

    flat->lpVtbl->Unlock2D(flat);
  }
  else if (SUCCEEDED(buffer->lpVtbl->Lock(buffer, &data, nullptr, &len))) {
    if (len >= need) {
      show(d, data, d->stride, time);
    }

    buffer->lpVtbl->Unlock(buffer);
  }

  if (flat != nullptr) {
    flat->lpVtbl->Release(flat);
  }

  buffer->lpVtbl->Release(buffer);
}

// what the decoder has ready. false when it gave up on the stream.
static bool decoder_drain(VideoDecoder *d) {
  for (;;) {
    IMFSample *sample = nullptr;
    HRESULT hr = output_next(d->mft, &d->out, &sample);

    if (hr == MF_E_TRANSFORM_STREAM_CHANGE && SUCCEEDED(decoder_output(d))) {
      continue;
    }

    if (FAILED(hr)) {
      return hr == MF_E_TRANSFORM_NEED_MORE_INPUT;
    }

    decoded(d, sample);
    sample->lpVtbl->Release(sample);
  }
}

bool video_decoder_push(VideoDecoder *d, const uint8_t *data, size_t len,
                        uint64_t time) {
  IMFMediaBuffer *buffer = nullptr;
  IMFSample *sample = nullptr;
  BYTE *to = nullptr;
  LONGLONG at = d->pushed * TICK;

  if (len == 0 || len > UINT32_MAX || !follows(d, data, len) ||
      (sample = sample_of((DWORD)len, &buffer)) == nullptr) {
    return false;
  }

  HRESULT hr = buffer->lpVtbl->Lock(buffer, &to, nullptr, nullptr);

  if (SUCCEEDED(hr)) {
    memcpy(to, data, len);
    buffer->lpVtbl->Unlock(buffer);
    buffer->lpVtbl->SetCurrentLength(buffer, (DWORD)len);
    sample->lpVtbl->SetSampleTime(sample, at);
    sample->lpVtbl->SetSampleDuration(sample, TICK);
    hr = d->mft->lpVtbl->ProcessInput(d->mft, 0, sample, 0);
  }

  bool drained = true;

  if (hr == MF_E_NOTACCEPTING) {
    drained = decoder_drain(d);
    hr = d->mft->lpVtbl->ProcessInput(d->mft, 0, sample, 0);
  }

  if (SUCCEEDED(hr)) {
    d->pushed++;
    times_keep(&d->times, at, time);
    drained = decoder_drain(d) && drained;
  }

  buffer->lpVtbl->Release(buffer);
  sample->lpVtbl->Release(sample);

  // what it holds is of no use to the keyframe that comes next.
  if (FAILED(hr) || !drained) {
    d->mft->lpVtbl->ProcessMessage(d->mft, MFT_MESSAGE_COMMAND_FLUSH, 0);
    d->followed = false;
    return false;
  }

  return true;
}

void video_decoder_free(VideoDecoder *d) {
  if (d == nullptr) {
    return;
  }

  if (d->mft != nullptr) {
    d->mft->lpVtbl->Release(d->mft);
  }

  output_free(&d->out);
  free(d);
}
