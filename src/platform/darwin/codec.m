#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>

#include <stdatomic.h>
#include <time.h>

#include "voice/codec.h"

constexpr uint8_t START[4] = {0, 0, 0, 1};
// the bytes of the length VideoToolbox wants before each nal instead.
constexpr size_t LENGTH = 4;
// the frames the encoder may hold at once, the ones after are dropped.
constexpr uint64_t HELD_MOST = 4;
constexpr size_t SLOTS = 16;
// how far over its bitrate a second of pictures may go, as the encoder is
// told.
constexpr double BURST = 1.5;
// the seconds of its bitrate the encoder may be ahead by before frames are
// dropped: room for a keyframe.
constexpr double AHEAD_MOST = 1;
constexpr double MICROS = 1e6;

/* ========================================================================== */
/* the encoder.                                                               */
/* ========================================================================== */

struct VideoEncoder {
  VideoEncoderEvents e;
  uint32_t width, height;
  VTCompressionSessionRef session;
  // every frame is brought into a buffer of this pool: nv12 of the
  // encoder's size, bt.601 in the studio range.
  CVPixelBufferPoolRef pool;
  VTPixelTransferSessionRef transfer;
  uint8_t *planes;
  // the picture being handed over, the output thread's.
  uint8_t *out;
  size_t cap;
  // what each frame in the encoder was pushed with, by its count.
  struct {
    uint64_t time;
    bool keyframe;
  } slots[SLOTS];
  uint64_t pushed;
  atomic_uint_fast64_t done;
  // the bitrate asked for, and the one the session has.
  atomic_uint wanted;
  uint32_t bitrate;
  // a keyframe was asked for with a frame that never came out.
  atomic_bool owed;
  int64_t last;
  // the bytes that came out, and how many of them are over the bitrate
  // since `paid`. the encoder holds its bitrate on what it can compress
  // that far, and takes whatever it needs on what it cannot: frames are
  // dropped then.
  atomic_uint_fast64_t sent;
  uint64_t counted;
  double debt;
  int64_t paid;
};

// adds a nal behind its start code, from memory or from `at` in a block.
static bool put(VideoEncoder *enc, size_t *len, const uint8_t *nal,
                size_t size, CMBlockBufferRef from, size_t at) {
  if (*len + sizeof START + size > enc->cap) {
    size_t cap = (*len + sizeof START + size) * 2;
    uint8_t *grown = realloc(enc->out, cap);

    if (grown == nullptr) {
      return false;
    }

    enc->out = grown;
    enc->cap = cap;
  }

  uint8_t *to = enc->out + *len;

  memcpy(to, START, sizeof START);

  if (nal != nullptr) {
    memcpy(to + sizeof START, nal, size);
  }
  else if (CMBlockBufferCopyDataBytes(from, at, size, to + sizeof START) !=
           kCMBlockBufferNoErr) {
    return false;
  }

  *len += sizeof START + size;
  return true;
}

// VideoToolbox gives each nal behind its length and keeps the sps and the
// pps apart, in the format of the sample.
static bool annex_b(VideoEncoder *enc, CMSampleBufferRef sample, bool keyframe,
                    size_t *len) {
  CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample);
  CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample);
  size_t sets = 0, total = block != nullptr ? CMBlockBufferGetDataLength(block)
                                            : 0;
  int prefix = 0;

  if (format == nullptr ||
      CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
        format, 0, nullptr, nullptr, &sets, &prefix) != noErr ||
      prefix < 1 || prefix > 4) {
    return false;
  }

  *len = 0;

  for (size_t i = 0; keyframe && i < sets; i++) {
    const uint8_t *set = nullptr;
    size_t size = 0;

    if (CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
          format, i, &set, &size, nullptr, nullptr) != noErr ||
        !put(enc, len, set, size, nullptr, 0)) {
      return false;
    }
  }

  for (size_t at = 0; at + (size_t)prefix <= total;) {
    uint8_t bytes[4] = {};
    size_t size = 0;

    if (CMBlockBufferCopyDataBytes(block, at, (size_t)prefix, bytes) !=
        kCMBlockBufferNoErr) {
      return false;
    }

    for (int i = 0; i < prefix; i++) {
      size = size << 8 | bytes[i];
    }

    at += (size_t)prefix;

    if (size > total - at || !put(enc, len, nullptr, size, block, at)) {
      return false;
    }

    at += size;
  }

  return *len != 0;
}

static void on_encoded(void *ctx, void *count, OSStatus status,
                       VTEncodeInfoFlags flags, CMSampleBufferRef sample) {
  VideoEncoder *enc = ctx;
  uint64_t n = (uintptr_t)count;
  uint64_t time = enc->slots[n % SLOTS].time;
  bool asked = enc->slots[n % SLOTS].keyframe;
  size_t len = 0;

  if (status == noErr && sample != nullptr &&
      !(flags & kVTEncodeInfo_FrameDropped)) {
    CFArrayRef all = CMSampleBufferGetSampleAttachmentsArray(sample, false);
    CFDictionaryRef first = all != nullptr && CFArrayGetCount(all) > 0
                              ? CFArrayGetValueAtIndex(all, 0)
                              : nullptr;
    CFTypeRef later = first != nullptr
                        ? CFDictionaryGetValue(first,
                                               kCMSampleAttachmentKey_NotSync)
                        : nullptr;
    bool keyframe = later != kCFBooleanTrue;

    if (annex_b(enc, sample, keyframe, &len)) {
      atomic_fetch_add(&enc->sent, len);
      enc->e.encoded(enc->e.ctx, enc->out, len, time, keyframe);
      asked = false;
    }
  }

  if (asked) {
    atomic_store(&enc->owed, true);
  }

  atomic_store(&enc->done, n + 1);
}

static void set_number(VTSessionRef session, CFStringRef key, double value) {
  VTSessionSetProperty(session, key, (__bridge CFNumberRef)@(value));
}

static void limit(VideoEncoder *enc, uint32_t bitrate) {
  NSArray *limits = @[@((double)bitrate * BURST / 8), @1.0];

  enc->bitrate = bitrate;
  set_number(enc->session, kVTCompressionPropertyKey_AverageBitRate, bitrate);
  VTSessionSetProperty(enc->session, kVTCompressionPropertyKey_DataRateLimits,
                       (__bridge CFArrayRef)limits);
}

static bool prepare(VideoEncoder *enc, const VideoEncoding *how) {
  NSDictionary *hardware = @{
    (id)kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder :
      @YES,
  };
  NSDictionary *buffers = @{
    (id)kCVPixelBufferPixelFormatTypeKey :
      @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
    (id)kCVPixelBufferWidthKey : @(how->width),
    (id)kCVPixelBufferHeightKey : @(how->height),
    (id)kCVPixelBufferIOSurfacePropertiesKey : @{},
  };

  if (VTCompressionSessionCreate(nullptr, (int32_t)how->width,
                                 (int32_t)how->height, kCMVideoCodecType_H264,
                                 (__bridge CFDictionaryRef)hardware, nullptr,
                                 nullptr, on_encoded, enc,
                                 &enc->session) != noErr ||
      CVPixelBufferPoolCreate(nullptr, nullptr,
                              (__bridge CFDictionaryRef)buffers,
                              &enc->pool) != kCVReturnSuccess ||
      VTPixelTransferSessionCreate(nullptr, &enc->transfer) != noErr) {
    return false;
  }

  VTSessionRef s = enc->session;

  VTSessionSetProperty(s, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
  VTSessionSetProperty(s, kVTCompressionPropertyKey_AllowFrameReordering,
                       kCFBooleanFalse);

  // a screen is mostly still, so the bits main's entropy coding saves go to
  // its text. a camera stays at what every decoder reads.
  if (how->screen) {
    VTSessionSetProperty(s, kVTCompressionPropertyKey_ProfileLevel,
                         kVTProfileLevel_H264_Main_AutoLevel);
    VTSessionSetProperty(s, kVTCompressionPropertyKey_H264EntropyMode,
                         kVTH264EntropyMode_CABAC);
  }
  else if (VTSessionSetProperty(
             s, kVTCompressionPropertyKey_ProfileLevel,
             kVTProfileLevel_H264_ConstrainedBaseline_AutoLevel) != noErr) {
    VTSessionSetProperty(s, kVTCompressionPropertyKey_ProfileLevel,
                         kVTProfileLevel_H264_Baseline_AutoLevel);
  }

  // a keyframe only when asked for.
  set_number(s, kVTCompressionPropertyKey_MaxKeyFrameInterval, INT32_MAX);
  set_number(s, kVTCompressionPropertyKey_ExpectedFrameRate, how->fps);
  VTSessionSetProperty(s, kVTCompressionPropertyKey_ColorPrimaries,
                       kCVImageBufferColorPrimaries_ITU_R_709_2);
  VTSessionSetProperty(s, kVTCompressionPropertyKey_TransferFunction,
                       kCVImageBufferTransferFunction_ITU_R_709_2);
  VTSessionSetProperty(s, kVTCompressionPropertyKey_YCbCrMatrix,
                       kCVImageBufferYCbCrMatrix_ITU_R_601_4);
  limit(enc, how->bitrate);

  VTSessionSetProperty(enc->transfer, kVTPixelTransferPropertyKey_RealTime,
                       kCFBooleanTrue);
  VTSessionSetProperty(enc->transfer,
                       kVTPixelTransferPropertyKey_DestinationColorPrimaries,
                       kCVImageBufferColorPrimaries_ITU_R_709_2);
  VTSessionSetProperty(enc->transfer,
                       kVTPixelTransferPropertyKey_DestinationTransferFunction,
                       kCVImageBufferTransferFunction_ITU_R_709_2);
  VTSessionSetProperty(enc->transfer,
                       kVTPixelTransferPropertyKey_DestinationYCbCrMatrix,
                       kCVImageBufferYCbCrMatrix_ITU_R_601_4);

  return VTCompressionSessionPrepareToEncodeFrames(enc->session) == noErr;
}

VideoEncoder *video_encoder_new(const VideoEncoding *how,
                                const VideoEncoderEvents *e) {
  VideoEncoder *enc = calloc(1, sizeof *enc);

  if (enc == nullptr) {
    return nullptr;
  }

  enc->e = *e;
  enc->width = how->width;
  enc->height = how->height;
  atomic_store(&enc->wanted, how->bitrate);
  enc->planes = malloc(frame_i420_size(how->width, how->height));

  @autoreleasepool {
    if (enc->planes == nullptr || !prepare(enc, how)) {
      video_encoder_free(enc);
      return nullptr;
    }
  }

  return enc;
}

// the planes of a buffer of the system's, locked for reading.
static bool read_native(CVPixelBufferRef pixels, VideoFrame *f) {
  OSType format = CVPixelBufferGetPixelFormatType(pixels);
  bool full = format == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;

  if (format != kCVPixelFormatType_32BGRA && !full &&
      format != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) {
    return false;
  }

  if (CVPixelBufferLockBaseAddress(pixels, kCVPixelBufferLock_ReadOnly) !=
      kCVReturnSuccess) {
    return false;
  }

  f->width = (uint32_t)CVPixelBufferGetWidth(pixels);
  f->height = (uint32_t)CVPixelBufferGetHeight(pixels);

  if (format == kCVPixelFormatType_32BGRA) {
    f->format = FRAME_BGRA;
    f->planes[0] = CVPixelBufferGetBaseAddress(pixels);
    f->strides[0] = (uint32_t)CVPixelBufferGetBytesPerRow(pixels);
    return true;
  }

  CFTypeRef matrix = CVBufferCopyAttachment(
    pixels, kCVImageBufferYCbCrMatrixKey, nullptr);

  f->format = FRAME_NV12;
  f->full_range = full;
  f->bt709 = matrix != nullptr &&
             CFEqual(matrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2);

  if (matrix != nullptr) {
    CFRelease(matrix);
  }

  for (size_t i = 0; i < 2; i++) {
    f->planes[i] = CVPixelBufferGetBaseAddressOfPlane(pixels, i);
    f->strides[i] = (uint32_t)CVPixelBufferGetBytesPerRowOfPlane(pixels, i);
  }

  return true;
}

// a frame of plain planes, or one to flip back, through the cpu.
static bool draw(VideoEncoder *enc, const VideoFrame *f, CVPixelBufferRef to) {
  CVPixelBufferRef from = f->planes[0] == nullptr ? f->native : nullptr;
  VideoFrame plain = *f;
  uint32_t width = enc->width, height = enc->height;

  if (from != nullptr && !read_native(from, &plain)) {
    return false;
  }

  bool ok = frame_to_i420(&plain, enc->planes, width, height);

  if (from != nullptr) {
    CVPixelBufferUnlockBaseAddress(from, kCVPixelBufferLock_ReadOnly);
  }

  if (!ok || CVPixelBufferLockBaseAddress(to, 0) != kCVReturnSuccess) {
    return false;
  }

  uint8_t *luma = CVPixelBufferGetBaseAddressOfPlane(to, 0);
  uint8_t *chroma = CVPixelBufferGetBaseAddressOfPlane(to, 1);
  size_t luma_stride = CVPixelBufferGetBytesPerRowOfPlane(to, 0);
  size_t chroma_stride = CVPixelBufferGetBytesPerRowOfPlane(to, 1);
  const uint8_t *u = enc->planes + (size_t)width * height;
  const uint8_t *v = u + (size_t)(width / 2) * (height / 2);

  for (uint32_t y = 0; y < height; y++) {
    memcpy(luma + y * luma_stride, enc->planes + (size_t)y * width, width);
  }

  for (uint32_t y = 0; y < height / 2; y++) {
    uint8_t *row = chroma + y * chroma_stride;

    for (uint32_t x = 0; x < width / 2; x++) {
      row[x * 2] = u[(size_t)y * (width / 2) + x];
      row[x * 2 + 1] = v[(size_t)y * (width / 2) + x];
    }
  }

  CVPixelBufferUnlockBaseAddress(to, 0);
  return true;
}

// whether too much came out lately for another picture to go.
static bool indebted(VideoEncoder *enc, int64_t now) {
  uint64_t sent = atomic_load(&enc->sent);
  double rate = enc->bitrate / 8.0;

  enc->debt += (double)(sent - enc->counted) -
               (double)(now - enc->paid) / MICROS * rate;
  enc->debt = enc->debt > 0 ? enc->debt : 0;
  enc->counted = sent;
  enc->paid = now;
  return enc->debt > rate * AHEAD_MOST;
}

void video_encoder_push(VideoEncoder *enc, const VideoFrame *f,
                        bool keyframe) {
  // the encoder paces its bits on when frames come, not on the times they
  // carry, which are whatever their source counts in.
  int64_t now = (int64_t)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000);
  uint32_t wanted = atomic_load(&enc->wanted);
  CVPixelBufferRef pixels = nullptr;

  keyframe |= atomic_exchange(&enc->owed, false);

  @autoreleasepool {
    if (wanted != enc->bitrate) {
      limit(enc, wanted);
    }

    uint64_t done = atomic_load(&enc->done);
    bool ok = !indebted(enc, now) &&
              (enc->pushed <= done || enc->pushed - done < HELD_MOST) &&
              CVPixelBufferPoolCreatePixelBuffer(nullptr, enc->pool, &pixels) ==
                kCVReturnSuccess;

    // the system scales and converts its own buffers faster than the cpu,
    // but it does not flip.
    bool moved = ok && f->native != nullptr && !f->mirrored &&
                 VTPixelTransferSessionTransferImage(enc->transfer, f->native,
                                                     pixels) == noErr;

    if (ok && !moved) {
      CVBufferSetAttachment(pixels, kCVImageBufferYCbCrMatrixKey,
                            kCVImageBufferYCbCrMatrix_ITU_R_601_4,
                            kCVAttachmentMode_ShouldPropagate);
      ok = draw(enc, f, pixels);
    }

    if (ok) {
      uint64_t n = enc->pushed++;
      NSDictionary *forced = @{
        (id)kVTEncodeFrameOptionKey_ForceKeyFrame : @YES,
      };

      enc->last = now > enc->last ? now : enc->last + 1;
      enc->slots[n % SLOTS].time = f->time;
      enc->slots[n % SLOTS].keyframe = keyframe;

      if (VTCompressionSessionEncodeFrame(
            enc->session, pixels, CMTimeMake(enc->last, (int32_t)MICROS),
            kCMTimeInvalid,
            keyframe ? (__bridge CFDictionaryRef)forced : nullptr,
            (void *)(uintptr_t)n, nullptr) != noErr) {
        enc->pushed--;
        ok = false;
      }
    }

    if (!ok && keyframe) {
      atomic_store(&enc->owed, true);
    }
  }

  CVPixelBufferRelease(pixels);
}

void video_encoder_set_bitrate(VideoEncoder *enc, uint32_t bitrate) {
  atomic_store(&enc->wanted, bitrate);
}

void video_encoder_free(VideoEncoder *enc) {
  if (enc == nullptr) {
    return;
  }

  if (enc->session != nullptr) {
    VTCompressionSessionCompleteFrames(enc->session, kCMTimeInvalid);
    VTCompressionSessionInvalidate(enc->session);
    CFRelease(enc->session);
  }

  if (enc->transfer != nullptr) {
    VTPixelTransferSessionInvalidate(enc->transfer);
    CFRelease(enc->transfer);
  }

  CVPixelBufferPoolRelease(enc->pool);
  free(enc->planes);
  free(enc->out);
  free(enc);
}

/* ========================================================================== */
/* the decoder.                                                               */
/* ========================================================================== */

enum : uint8_t {
  NAL_IDR = 5,
  NAL_SPS = 7,
  NAL_PPS = 8,
  NAL_DELIMITER = 9,
  NAL_FILLER = 12,
};

constexpr size_t SETS_MOST = 8;

struct VideoDecoder {
  VideoDecoderEvents e;
  VTDecompressionSessionRef session;
  CMVideoFormatDescriptionRef format;
  // the sps and the pps the format was made of, each behind its length.
  uint8_t *sets;
  size_t sets_len;
  // a picture failed: nothing decodes until a keyframe, which gets a
  // session of its own.
  atomic_bool broken;
};

// the nal after `*at` without its start code, false when there is none.
static bool next_nal(const uint8_t *data, size_t len, size_t *at,
                     const uint8_t **nal, size_t *size) {
  size_t from = *at;

  while (from + 3 <= len &&
         !(data[from] == 0 && data[from + 1] == 0 && data[from + 2] == 1)) {
    from++;
  }

  if (from + 3 >= len) {
    return false;
  }

  size_t end = from += 3;

  while (end + 3 <= len &&
         !(data[end] == 0 && data[end + 1] == 0 && data[end + 2] == 1)) {
    end++;
  }

  if (end + 3 > len) {
    end = len;
  }

  *at = end;

  // a nal never ends with a zero: these are the next start code's, or
  // padding.
  while (end > from && data[end - 1] == 0) {
    end--;
  }

  *nal = data + from;
  *size = end - from;
  return true;
}

static void on_decoded(void *ctx, void *time, OSStatus status,
                       VTDecodeInfoFlags, CVImageBufferRef image, CMTime,
                       CMTime) {
  VideoDecoder *d = ctx;

  if (status != noErr) {
    // once for all the pictures that fail until the keyframe.
    if (!atomic_exchange(&d->broken, true) && d->e.failed != nullptr) {
      d->e.failed(d->e.ctx);
    }

    return;
  }

  // a picture decoded but not given is only one less to show.
  if (image == nullptr ||
      CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly) !=
        kCVReturnSuccess) {
    return;
  }

  VideoFrame f = {
    .format = FRAME_BGRA,
    .width = (uint32_t)CVPixelBufferGetWidth(image),
    .height = (uint32_t)CVPixelBufferGetHeight(image),
    .planes = {CVPixelBufferGetBaseAddress(image)},
    .strides = {(uint32_t)CVPixelBufferGetBytesPerRow(image)},
    .time = (uintptr_t)time,
    .native = image,
  };

  d->e.decoded(d->e.ctx, &f);
  CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
}

static void close_session(VideoDecoder *d) {
  if (d->session != nullptr) {
    VTDecompressionSessionWaitForAsynchronousFrames(d->session);
    VTDecompressionSessionInvalidate(d->session);
    CFRelease(d->session);
    d->session = nullptr;
  }
}

static bool open_session(VideoDecoder *d) {
  NSDictionary *pictures = @{
    (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
    (id)kCVPixelBufferMetalCompatibilityKey : @YES,
    (id)kCVPixelBufferIOSurfacePropertiesKey : @{},
  };
  VTDecompressionOutputCallbackRecord output = {on_decoded, d};

  if (VTDecompressionSessionCreate(nullptr, d->format, nullptr,
                                   (__bridge CFDictionaryRef)pictures, &output,
                                   &d->session) != noErr) {
    d->session = nullptr;
    return false;
  }

  VTSessionSetProperty(d->session, kVTDecompressionPropertyKey_RealTime,
                       kCFBooleanTrue);
  return true;
}

// takes the sps and the pps of a keyframe, with a new session when the one
// there cannot go on with them.
static bool follow(VideoDecoder *d, const uint8_t *sets, size_t len,
                   const uint8_t *const *each, const size_t *sizes,
                   size_t count) {
  bool same = len == d->sets_len && memcmp(sets, d->sets, len) == 0;
  bool broken = atomic_load(&d->broken);

  if (same && d->session != nullptr && !broken) {
    return true;
  }

  if (!same) {
    CMVideoFormatDescriptionRef format = nullptr;
    uint8_t *kept = malloc(len);

    if (kept == nullptr ||
        CMVideoFormatDescriptionCreateFromH264ParameterSets(
          nullptr, count, each, sizes, LENGTH, &format) != noErr) {
      free(kept);
      return false;
    }

    if (d->format != nullptr) {
      CFRelease(d->format);
    }

    memcpy(kept, sets, len);
    free(d->sets);
    d->sets = kept;
    d->sets_len = len;
    d->format = format;

    if (d->session != nullptr && !broken &&
        VTDecompressionSessionCanAcceptFormatDescription(d->session, format)) {
      return true;
    }
  }

  close_session(d);
  return open_session(d);
}

VideoDecoder *video_decoder_new(const VideoDecoderEvents *e) {
  VideoDecoder *d = calloc(1, sizeof *d);

  if (d != nullptr) {
    d->e = *e;
  }

  return d;
}

bool video_decoder_push(VideoDecoder *d, const uint8_t *data, size_t len,
                        uint64_t time) {
  const uint8_t *each[SETS_MOST], *nal;
  size_t sizes[SETS_MOST], nsps = 0, npps = 0, size, total = 0;
  bool idr = false;

  // the sps before the pps, as the format wants them.
  for (uint8_t type = NAL_SPS; type <= NAL_PPS; type++) {
    for (size_t at = 0; next_nal(data, len, &at, &nal, &size);) {
      if (size != 0 && (nal[0] & 31) == type && nsps + npps < SETS_MOST) {
        each[nsps + npps] = nal;
        sizes[nsps + npps] = size;
        type == NAL_SPS ? nsps++ : npps++;
      }
    }
  }

  for (size_t at = 0; next_nal(data, len, &at, &nal, &size);) {
    uint8_t type = size != 0 ? nal[0] & 31 : NAL_FILLER;

    if (type != NAL_SPS && type != NAL_PPS &&
        (type < NAL_DELIMITER || type > NAL_FILLER)) {
      total += LENGTH + size;
      idr |= type == NAL_IDR;
    }
  }

  @autoreleasepool {
    if (nsps != 0 && npps != 0) {
      size_t sets_len = 0;

      for (size_t i = 0; i < nsps + npps; i++) {
        sets_len += sizeof(uint32_t) + sizes[i];
      }

      uint8_t *sets = malloc(sets_len);

      if (sets == nullptr) {
        return false;
      }

      for (size_t i = 0, at = 0; i < nsps + npps; i++) {
        uint32_t length = (uint32_t)sizes[i];

        memcpy(sets + at, &length, sizeof length);
        memcpy(sets + at + sizeof length, each[i], sizes[i]);
        at += sizeof length + sizes[i];
      }

      bool ok = follow(d, sets, sets_len, each, sizes, nsps + npps);

      free(sets);

      if (!ok) {
        return false;
      }

      atomic_store(&d->broken, false);
    }
    else if (idr && atomic_load(&d->broken) && d->format != nullptr) {
      close_session(d);

      if (!open_session(d)) {
        return false;
      }

      atomic_store(&d->broken, false);
    }
  }

  if (d->session == nullptr || atomic_load(&d->broken)) {
    return false;
  }

  if (total == 0) {
    return true;
  }

  CMBlockBufferRef block = nullptr;
  CMSampleBufferRef sample = nullptr;
  char *to = nullptr;
  bool ok = CMBlockBufferCreateWithMemoryBlock(
              nullptr, nullptr, total, nullptr, nullptr, 0, total,
              kCMBlockBufferAssureMemoryNowFlag, &block) ==
              kCMBlockBufferNoErr &&
            CMBlockBufferGetDataPointer(block, 0, nullptr, nullptr, &to) ==
              kCMBlockBufferNoErr;

  for (size_t at = 0; ok && next_nal(data, len, &at, &nal, &size);) {
    uint8_t type = size != 0 ? nal[0] & 31 : NAL_FILLER;

    if (type != NAL_SPS && type != NAL_PPS &&
        (type < NAL_DELIMITER || type > NAL_FILLER)) {
      uint8_t length[LENGTH] = {(uint8_t)(size >> 24), (uint8_t)(size >> 16),
                                (uint8_t)(size >> 8), (uint8_t)size};

      memcpy(to, length, sizeof length);
      memcpy(to + sizeof length, nal, size);
      to += sizeof length + size;
    }
  }

  ok = ok && CMSampleBufferCreateReady(nullptr, block, d->format, 1, 0,
                                       nullptr, 1, &total, &sample) == noErr;

  // pictures come out in the order they went in: no temporal processing.
  if (ok && VTDecompressionSessionDecodeFrame(
              d->session, sample,
              kVTDecodeFrame_EnableAsynchronousDecompression,
              (void *)(uintptr_t)time, nullptr) != noErr) {
    atomic_store(&d->broken, true);
    ok = false;
  }

  if (sample != nullptr) {
    CFRelease(sample);
  }

  if (block != nullptr) {
    CFRelease(block);
  }

  return ok;
}

void video_decoder_free(VideoDecoder *d) {
  if (d == nullptr) {
    return;
  }

  close_session(d);

  if (d->format != nullptr) {
    CFRelease(d->format);
  }

  free(d->sets);
  free(d);
}
