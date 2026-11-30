#import <CoreVideo/CoreVideo.h>
#import <Metal/Metal.h>

#include <pthread.h>
#include <stdatomic.h>

#include "platform/platform.h"

// QuickDraw has a struct of this name, which Metal's headers still bring.
#define Picture QuarrelPicture

#include "voice/picture.h"

// the pictures the gpu may still read from, a frame in flight or two.
constexpr uint32_t KEPT = 3;

struct Picture {
  pthread_mutex_t lock;
  // the frame waiting for the main thread, the lock held: a buffer of the
  // system's, which the gpu reads as it is, or pixels of ours to upload.
  CVPixelBufferRef waiting;
  uint8_t *pixels;
  size_t cap;
  uint32_t pending_width, pending_height;
  bool pending;

  // the main thread's.
  CVMetalTextureRef kept[KEPT];
  uint32_t next_kept;
  // where pixels of ours are uploaded.
  id<MTLTexture> own;
  civue_texture texture;
  uint32_t width, height;
};

static civue_gfx *gfx;
static void (*on_changed)(void);
static atomic_bool told;
static CVMetalTextureCacheRef cache;

// textures the frame being drawn may still name, freed once it is done.
static civue_texture *dropped;
static size_t ndropped;
static bool dropping;

void pictures_start(civue_gfx *g, void (*changed)(void)) {
  gfx = g;
  on_changed = changed;

  if (cache == nullptr) {
    CVMetalTextureCacheCreate(
      nullptr, nullptr, (__bridge id<MTLDevice>)civue_gfx_device(g), nullptr,
      &cache);
  }
}

static void drop(void *) {
  for (size_t i = 0; i < ndropped; i++) {
    civue_gfx_free_texture(gfx, dropped[i]);
  }

  ndropped = 0;
  dropping = false;
}

static void retire(civue_texture texture) {
  if (texture == 0) {
    return;
  }

  civue_texture *grown = realloc(dropped, (ndropped + 1) * sizeof *grown);

  if (grown == nullptr) {
    civue_gfx_free_texture(gfx, texture);
    return;
  }

  dropped = grown;
  dropped[ndropped++] = texture;

  if (!dropping) {
    dropping = true;
    platform_post(drop, nullptr);
  }
}

Picture *picture_new(void) {
  Picture *p = gfx != nullptr ? calloc(1, sizeof *p) : nullptr;

  if (p != nullptr) {
    pthread_mutex_init(&p->lock, nullptr);
  }

  return p;
}

// lets go of what is shown: the texture, and the buffers it reads from.
static void forget(Picture *p) {
  retire(p->texture);
  p->texture = 0;
  p->own = nil;

  for (uint32_t i = 0; i < KEPT; i++) {
    if (p->kept[i] != nullptr) {
      CFRelease(p->kept[i]);
      p->kept[i] = nullptr;
    }
  }
}

void picture_free(Picture *p) {
  if (p == nullptr) {
    return;
  }

  forget(p);
  CVPixelBufferRelease(p->waiting);
  pthread_mutex_destroy(&p->lock);
  free(p->pixels);
  free(p);
}

static void tell(void *) {
  atomic_store(&told, false);

  if (on_changed != nullptr) {
    on_changed();
  }
}

void picture_show(Picture *p, const VideoFrame *f) {
  CVPixelBufferRef native = f->native, before = nullptr;
  size_t size = (size_t)f->width * f->height * 4;

  // a buffer the gpu can read is kept as it is, anything else is copied.
  if (native != nullptr && cache != nullptr &&
      CVPixelBufferGetPixelFormatType(native) == kCVPixelFormatType_32BGRA &&
      CVPixelBufferGetIOSurface(native) != nullptr) {
    CVPixelBufferRetain(native);
    pthread_mutex_lock(&p->lock);
    before = p->waiting;
    p->waiting = native;
    p->pending = false;
    pthread_mutex_unlock(&p->lock);
  }
  else {
    pthread_mutex_lock(&p->lock);

    if (size > p->cap) {
      free(p->pixels);
      p->pixels = malloc(size);
      p->cap = p->pixels != nullptr ? size : 0;
    }

    if (p->pixels != nullptr && size != 0 &&
        frame_to_rgba(f, p->pixels, f->width * 4)) {
      before = p->waiting;
      p->waiting = nullptr;
      p->pending_width = f->width;
      p->pending_height = f->height;
      p->pending = true;
    }

    pthread_mutex_unlock(&p->lock);
  }

  CVPixelBufferRelease(before);

  // one wake for all the frames that came since the main thread last ran.
  if (!atomic_exchange(&told, true)) {
    platform_post(tell, nullptr);
  }
}

void picture_clear(Picture *p) {
  pthread_mutex_lock(&p->lock);

  CVPixelBufferRef waiting = p->waiting;

  p->waiting = nullptr;
  p->pending = false;
  pthread_mutex_unlock(&p->lock);
  CVPixelBufferRelease(waiting);
  forget(p);
}

static void point(Picture *p, id<MTLTexture> texture) {
  if (p->texture == 0) {
    p->texture = civue_gfx_register_texture(gfx, (__bridge void *)texture);
  }
  else {
    civue_gfx_update_texture(gfx, p->texture, (__bridge void *)texture);
  }

  p->width = (uint32_t)texture.width;
  p->height = (uint32_t)texture.height;
}

static void upload(Picture *p, MTLPixelFormat format, uint32_t width,
                   uint32_t height, const void *pixels, size_t stride) {
  if (p->own == nil || p->own.width != width || p->own.height != height ||
      p->own.pixelFormat != format) {
    MTLTextureDescriptor *d =
      [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:format
                                                         width:width
                                                        height:height
                                                     mipmapped:NO];

    d.usage = MTLTextureUsageShaderRead;
    p->own = [(__bridge id<MTLDevice>)civue_gfx_device(gfx)
      newTextureWithDescriptor:d];

    if (p->own == nil) {
      return;
    }
  }

  [p->own replaceRegion:MTLRegionMake2D(0, 0, width, height)
            mipmapLevel:0
              withBytes:pixels
            bytesPerRow:stride];
  point(p, p->own);
}

// the buffer as a texture with no copy, kept until the gpu is surely done
// with the one it replaces.
static bool wrap(Picture *p, CVPixelBufferRef pixels) {
  CVMetalTextureRef made = nullptr;

  if (CVMetalTextureCacheCreateTextureFromImage(
        nullptr, cache, pixels, nullptr, MTLPixelFormatBGRA8Unorm,
        CVPixelBufferGetWidth(pixels), CVPixelBufferGetHeight(pixels), 0,
        &made) != kCVReturnSuccess) {
    return false;
  }

  id<MTLTexture> texture = CVMetalTextureGetTexture(made);

  if (texture == nil) {
    CFRelease(made);
    return false;
  }

  point(p, texture);

  if (p->kept[p->next_kept] != nullptr) {
    CFRelease(p->kept[p->next_kept]);
  }

  p->kept[p->next_kept] = made;
  p->next_kept = (p->next_kept + 1) % KEPT;
  CVMetalTextureCacheFlush(cache, 0);
  return true;
}

civue_texture picture_texture(Picture *p, uint32_t *width, uint32_t *height) {
  pthread_mutex_lock(&p->lock);

  CVPixelBufferRef waiting = p->waiting;

  p->waiting = nullptr;

  if (p->pending) {
    upload(p, MTLPixelFormatRGBA8Unorm, p->pending_width, p->pending_height,
           p->pixels, (size_t)p->pending_width * 4);
    p->pending = false;
  }

  pthread_mutex_unlock(&p->lock);

  if (waiting != nullptr && !wrap(p, waiting) &&
      CVPixelBufferLockBaseAddress(waiting, kCVPixelBufferLock_ReadOnly) ==
        kCVReturnSuccess) {
    upload(p, MTLPixelFormatBGRA8Unorm,
           (uint32_t)CVPixelBufferGetWidth(waiting),
           (uint32_t)CVPixelBufferGetHeight(waiting),
           CVPixelBufferGetBaseAddress(waiting),
           CVPixelBufferGetBytesPerRow(waiting));
    CVPixelBufferUnlockBaseAddress(waiting, kCVPixelBufferLock_ReadOnly);
  }

  CVPixelBufferRelease(waiting);

  if (p->texture == 0) {
    return 0;
  }

  *width = p->width;
  *height = p->height;
  return p->texture;
}
