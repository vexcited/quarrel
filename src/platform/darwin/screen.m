#import <AppKit/AppKit.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <stdatomic.h>
#include <time.h>

#include "voice/screen.h"

// what a still screen is handed over again after, and how often that is
// looked at: under half a second between two pictures, whatever happens.
constexpr uint64_t STILL_MICROS = 300000;
constexpr uint64_t LOOK_NANOS = 50 * NSEC_PER_MSEC;
// what a point's edge may be off by for the pixel it falls on to count.
constexpr double NEARLY = 0.01;
// the frames of sound interleaved at once.
constexpr size_t SOUND_FRAMES = 2048;

typedef enum : uint8_t {
  SHARE_PICKING,
  SHARE_STARTING,
  SHARE_RUNNING,
} ShareState;

@interface QuarrelScreenShare
    : NSObject <SCContentSharingPickerObserver, SCStreamDelegate,
                SCStreamOutput> {
@public
  ScreenOptions o;
  ScreenEvents e;
  ShareState state;
  SCStream *stream;
  // `picked` said yes and the share is not over: only then do its queues
  // hand anything over.
  atomic_bool live, over;

  // the picture queue's. the last picture, the part of it that is what is
  // shared, and when it was last handed over.
  CVPixelBufferRef last;
  uint32_t part_left, part_top, part_wide, part_tall;
  uint64_t shown, handed;
  dispatch_source_t still;
  // the size of what is shared in its own pixels, as the stream was last
  // sized for, and whether it is being sized again.
  uint32_t source_wide, source_tall;
  bool sizing;

  // the sound queue's.
  float mixed[SOUND_FRAMES * 2];
}
@end

// main thread.
static QuarrelScreenShare *share;
static char name[256];

static dispatch_queue_t pictures(void) {
  static dispatch_queue_t queue;
  static dispatch_once_t once;

  dispatch_once(&once, ^{
    queue = dispatch_queue_create("quarrel.screen", DISPATCH_QUEUE_SERIAL);
  });

  return queue;
}

static dispatch_queue_t sounds(void) {
  static dispatch_queue_t queue;
  static dispatch_once_t once;

  dispatch_once(&once, ^{
    queue = dispatch_queue_create("quarrel.screen.sound",
                                  DISPATCH_QUEUE_SERIAL);
  });

  return queue;
}

static uint64_t now(void) {
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000;
}

static void name_of(SCContentFilter *filter) {
  NSString *found = nil;
  SCWindow *window = filter.includedWindows.firstObject;
  SCDisplay *display = filter.includedDisplays.firstObject;

  if (filter.style == SCShareableContentStyleWindow && window != nil) {
    found = window.title.length != 0
              ? window.title
              : window.owningApplication.applicationName;
  }
  else if (display != nil) {
    for (NSScreen *screen in NSScreen.screens) {
      NSNumber *number = screen.deviceDescription[@"NSScreenNumber"];

      if (number.unsignedIntValue == display.displayID) {
        found = screen.localizedName;
      }
    }
  }

  snprintf(name, sizeof name, "%s", found.UTF8String ?: "");
}

@implementation QuarrelScreenShare

- (SCStreamConfiguration *)configurationOf:(uint32_t)width by:(uint32_t)height {
  SCStreamConfiguration *c = [SCStreamConfiguration new];
  uint32_t fit_wide, fit_tall;

  frame_fit(width, height, o.most_wide, o.most_tall, &fit_wide, &fit_tall);
  source_wide = width;
  source_tall = height;

  c.width = fit_wide;
  c.height = fit_tall;
  c.pixelFormat = kCVPixelFormatType_32BGRA;
  c.colorSpaceName = kCGColorSpaceSRGB;
  c.minimumFrameInterval = CMTimeMake(1, (int32_t)(o.fps != 0 ? o.fps : 30));
  c.showsCursor = YES;
  c.queueDepth = 6;
  // a window comes without the shadow around it, which is not its shape.
  c.ignoreShadowsSingleWindow = YES;
  c.capturesAudio = o.sound;
  c.excludesCurrentProcessAudio = YES;
  c.sampleRate = 48000;
  c.channelCount = 2;
  return c;
}

/* ========================================================================== */
/* pictures, on their queue.                                                  */
/* ========================================================================== */

- (void)hand:(uint64_t)time {
  if (CVPixelBufferLockBaseAddress(last, kCVPixelBufferLock_ReadOnly) !=
      kCVReturnSuccess) {
    return;
  }

  size_t stride = CVPixelBufferGetBytesPerRow(last);
  const uint8_t *pixels = CVPixelBufferGetBaseAddress(last);
  bool whole = part_wide == CVPixelBufferGetWidth(last) &&
               part_tall == CVPixelBufferGetHeight(last);
  VideoFrame f = {
    .format = FRAME_BGRA,
    .width = part_wide,
    .height = part_tall,
    .planes = {pixels + part_top * stride + (size_t)part_left * 4},
    .strides = {(uint32_t)stride},
    // a still picture comes again with the time it is now, which may be
    // past when the next one was drawn.
    .time = time > handed ? time : handed + 1,
    // a part of a buffer is not the buffer.
    .native = whole ? last : nullptr,
  };

  handed = f.time;
  shown = now();
  e.frame(e.ctx, &f);
  CVPixelBufferUnlockBaseAddress(last, kCVPixelBufferLock_ReadOnly);
}

// a window that changed size is fitted in the buffer of its old one, with
// nothing around it: the stream is sized again for its new shape.
- (void)size:(uint32_t)width by:(uint32_t)height {
  uint32_t off_wide = width > source_wide ? width - source_wide
                                          : source_wide - width;
  uint32_t off_tall = height > source_tall ? height - source_tall
                                           : source_tall - height;

  if (sizing || (off_wide <= 2 && off_tall <= 2)) {
    return;
  }

  sizing = true;
  [stream updateConfiguration:[self configurationOf:width by:height]
            completionHandler:^(NSError *) {
              dispatch_async(pictures(), ^{
                self->sizing = false;
              });
            }];
}

- (void)see:(CMSampleBufferRef)sample {
  NSArray *all =
    (__bridge NSArray *)CMSampleBufferGetSampleAttachmentsArray(sample, false);
  NSDictionary *info = all.firstObject;
  NSNumber *status = info[SCStreamFrameInfoStatus];
  CVPixelBufferRef pixels = CMSampleBufferGetImageBuffer(sample);
  CGRect content = CGRectNull;

  if (status.integerValue == SCFrameStatusStopped) {
    dispatch_async(dispatch_get_main_queue(), ^{
      [self end];
    });
    return;
  }

  // the other statuses come without a picture: nothing moved.
  if (pixels == nullptr || status == nil ||
      (status.integerValue != SCFrameStatusComplete &&
       status.integerValue != SCFrameStatusStarted)) {
    return;
  }

  size_t buffer_wide = CVPixelBufferGetWidth(pixels);
  size_t buffer_tall = CVPixelBufferGetHeight(pixels);
  double scale = [info[SCStreamFrameInfoScaleFactor] doubleValue];
  double shrunk = [info[SCStreamFrameInfoContentScale] doubleValue];
  NSDictionary *rect = info[SCStreamFrameInfoContentRect];

  part_left = part_top = 0;
  part_wide = (uint32_t)buffer_wide;
  part_tall = (uint32_t)buffer_tall;

  // where what is shared is in the buffer, in points: the pixels that are
  // all its own, not the ones at its edges that the background is mixed in.
  if (rect != nil && scale > 0 &&
      CGRectMakeWithDictionaryRepresentation(
        (__bridge CFDictionaryRef)rect, &content) &&
      !CGRectIsEmpty(content)) {
    double x0 = fmax(ceil(CGRectGetMinX(content) * scale - NEARLY), 0);
    double y0 = fmax(ceil(CGRectGetMinY(content) * scale - NEARLY), 0);
    double x1 = fmin(floor(CGRectGetMaxX(content) * scale + NEARLY),
                     (double)buffer_wide);
    double y1 = fmin(floor(CGRectGetMaxY(content) * scale + NEARLY),
                     (double)buffer_tall);

    if (x1 - x0 >= 2 && y1 - y0 >= 2) {
      part_left = (uint32_t)x0;
      part_top = (uint32_t)y0;
      part_wide = (uint32_t)(x1 - x0);
      part_tall = (uint32_t)(y1 - y0);
    }

    if (shrunk > 0) {
      [self size:(uint32_t)lround(content.size.width * scale / shrunk)
              by:(uint32_t)lround(content.size.height * scale / shrunk)];
    }
  }

  CVPixelBufferRetain(pixels);
  CVPixelBufferRelease(last);
  last = pixels;

  CMTime at = CMTimeConvertScale(CMSampleBufferGetPresentationTimeStamp(sample),
                                 1000000, kCMTimeRoundingMethod_Default);

  // a picture that comes before `picked` is kept for the one after.
  if (atomic_load(&live)) {
    [self hand:CMTIME_IS_NUMERIC(at) ? (uint64_t)at.value : now()];
  }
}

- (void)watch {
  still = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, pictures());
  dispatch_source_set_timer(still, DISPATCH_TIME_NOW, LOOK_NANOS,
                            LOOK_NANOS / 10);
  dispatch_source_set_event_handler(still, ^{
    uint64_t time = now();

    if (atomic_load(&self->live) && !atomic_load(&self->over) &&
        self->last != nullptr && time >= self->shown + STILL_MICROS) {
      [self hand:time];
    }
  });
  dispatch_resume(still);
}

/* ========================================================================== */
/* sound, on its queue.                                                       */
/* ========================================================================== */

- (void)hear:(CMSampleBufferRef)sample {
  CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription(sample);
  const AudioStreamBasicDescription *how = nullptr;

  if (format != nullptr) {
    how = CMAudioFormatDescriptionGetStreamBasicDescription(format);
  }

  struct {
    AudioBufferList list;
    AudioBuffer second;
  } buffers;
  CMBlockBufferRef block = nullptr;

  if (how == nullptr || how->mFormatID != kAudioFormatLinearPCM ||
      !(how->mFormatFlags & kAudioFormatFlagIsFloat) ||
      how->mBitsPerChannel != 32 || how->mSampleRate != 48000 ||
      how->mChannelsPerFrame < 1 || how->mChannelsPerFrame > 2 ||
      CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
        sample, nullptr, &buffers.list, sizeof buffers, nullptr, nullptr,
        kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &block) !=
        noErr) {
    return;
  }

  size_t frames = (size_t)CMSampleBufferGetNumSamples(sample);
  const float *first = buffers.list.mBuffers[0].mData;
  // each channel in a buffer of its own, or both in one, or only one.
  bool apart = buffers.list.mNumberBuffers == 2;
  const float *second = apart ? buffers.list.mBuffers[1].mData : first;
  size_t step = !apart && how->mChannelsPerFrame == 2 ? 2 : 1;

  if (first != nullptr && second != nullptr) {
    for (size_t at = 0; at < frames; at += SOUND_FRAMES) {
      size_t count = frames - at < SOUND_FRAMES ? frames - at : SOUND_FRAMES;

      for (size_t i = 0; i < count; i++) {
        mixed[i * 2] = first[(at + i) * step];
        mixed[i * 2 + 1] = second[(at + i) * step + (step - 1)];
      }

      e.sound(e.ctx, mixed, count);
    }
  }

  CFRelease(block);
}

- (void)stream:(SCStream *)from
  didOutputSampleBuffer:(CMSampleBufferRef)sample
                 ofType:(SCStreamOutputType)type {
  if (atomic_load(&over) || !CMSampleBufferIsValid(sample)) {
    return;
  }

  if (type == SCStreamOutputTypeScreen) {
    [self see:sample];
  }
  else if (type == SCStreamOutputTypeAudio && e.sound != nullptr &&
           atomic_load(&live)) {
    [self hear:sample];
  }
}

/* ========================================================================== */
/* the share, on the main thread.                                             */
/* ========================================================================== */

// lets go of everything. once it returned nothing of the share runs.
- (void)close {
  SCContentSharingPicker *picker = SCContentSharingPicker.sharedPicker;

  atomic_store(&over, true);
  [picker removeObserver:self];
  picker.active = NO;
  [stream stopCaptureWithCompletionHandler:nil];
  stream = nil;

  // what the queues were doing is waited for.
  dispatch_sync(pictures(), ^{
    if (self->still != nil) {
      dispatch_source_cancel(self->still);
      self->still = nil;
    }

    CVPixelBufferRelease(self->last);
    self->last = nullptr;
  });
  dispatch_sync(sounds(), ^{
  });

  name[0] = '\0';
  share = nil;
}

// over without screen_stop: who shares is told how, once it is all let go.
- (void)end {
  if (share != self) {
    return;
  }

  ScreenEvents events = e;
  bool running = state == SHARE_RUNNING;

  [self close];

  if (running) {
    events.ended(events.ctx);
  }
  else {
    events.picked(events.ctx, false);
  }
}

- (void)start:(SCContentFilter *)filter {
  CGRect content = filter.contentRect;
  double scale = filter.pointPixelScale > 0 ? filter.pointPixelScale : 1;
  SCStreamConfiguration *c =
    [self configurationOf:(uint32_t)lround(content.size.width * scale)
                       by:(uint32_t)lround(content.size.height * scale)];

  name_of(filter);
  state = SHARE_STARTING;
  stream = [[SCStream alloc] initWithFilter:filter
                              configuration:c
                                   delegate:self];

  if (stream == nil ||
      ![stream addStreamOutput:self
                          type:SCStreamOutputTypeScreen
            sampleHandlerQueue:pictures()
                         error:nil] ||
      (o.sound && ![stream addStreamOutput:self
                                      type:SCStreamOutputTypeAudio
                        sampleHandlerQueue:sounds()
                                     error:nil])) {
    [self end];
    return;
  }

  [stream startCaptureWithCompletionHandler:^(NSError *error) {
    dispatch_async(dispatch_get_main_queue(), ^{
      if (share != self || self->state != SHARE_STARTING) {
        return;
      }

      if (error != nil) {
        [self end];
        return;
      }

      self->state = SHARE_RUNNING;
      self->e.picked(self->e.ctx, true);

      if (share == self) {
        atomic_store(&self->live, true);
        [self watch];
      }
    });
  }];
}

- (void)contentSharingPicker:(SCContentSharingPicker *)picker
         didUpdateWithFilter:(SCContentFilter *)filter
                   forStream:(SCStream *)from {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (share != self) {
      return;
    }

    if (self->state == SHARE_PICKING) {
      [self start:filter];
      return;
    }

    // the user picked something else from the system's own controls: the
    // pictures find its size out by themselves.
    name_of(filter);
    [self->stream updateContentFilter:filter completionHandler:nil];
  });
}

- (void)contentSharingPicker:(SCContentSharingPicker *)picker
          didCancelForStream:(SCStream *)from {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (self->state == SHARE_PICKING) {
      [self end];
    }
  });
}

- (void)contentSharingPickerStartDidFailWithError:(NSError *)error {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (self->state == SHARE_PICKING) {
      [self end];
    }
  });
}

// the window closed, or the user stopped the share from the menu bar.
- (void)stream:(SCStream *)from didStopWithError:(NSError *)error {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (from == self->stream) {
      [self end];
    }
  });
}

@end

bool screen_share(const ScreenOptions *o, const ScreenEvents *e) {
  if (share != nil) {
    return false;
  }

  SCContentSharingPicker *picker = SCContentSharingPicker.sharedPicker;
  SCContentSharingPickerConfiguration *how =
    [SCContentSharingPickerConfiguration new];

  share = [QuarrelScreenShare new];
  share->o = *o;
  share->e = *e;

  how.allowedPickerModes = SCContentSharingPickerModeSingleWindow |
                           SCContentSharingPickerModeSingleDisplay;
  picker.defaultConfiguration = how;
  picker.maximumStreamCount = @1;
  [picker addObserver:share];
  picker.active = YES;
  [picker present];
  return true;
}

void screen_stop(void) {
  [share close];
}

bool screen_sharing(void) {
  return share != nil;
}

const char *screen_name(void) {
  return name;
}

bool screen_has_sound(void) {
  return true;
}
