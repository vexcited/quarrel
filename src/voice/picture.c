#include "voice/picture.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

#include "platform/platform.h"

/* ========================================================================== */
/* where the window is drawn on the cpu, Linux and Windows: a frame becomes   */
/* rgba on the thread that shows it, and an image of civue's on the main one. */
/* ========================================================================== */

struct Picture {
  pthread_mutex_t lock;
  // the frame waiting for the main thread, the lock held.
  uint8_t *pixels;
  size_t cap;
  uint32_t pending_width, pending_height;
  bool pending;

  // the main thread's.
  civue_texture texture;
  uint32_t width, height;
};

static civue_gfx *gfx;
static void (*on_changed)(void);
static atomic_bool told;

// textures the frame being drawn may still name, freed once it is done.
static civue_texture *dropped;
static size_t ndropped;
static bool dropping;

void pictures_start(civue_gfx *g, void (*changed)(void)) {
  gfx = g;
  on_changed = changed;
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

void picture_free(Picture *p) {
  if (p == nullptr) {
    return;
  }

  retire(p->texture);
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
  size_t size = (size_t)f->width * f->height * 4;

  pthread_mutex_lock(&p->lock);

  if (size > p->cap) {
    free(p->pixels);
    p->pixels = malloc(size);
    p->cap = p->pixels != nullptr ? size : 0;
  }

  if (p->pixels != nullptr && size != 0 &&
      frame_to_rgba(f, p->pixels, f->width * 4)) {
    p->pending_width = f->width;
    p->pending_height = f->height;
    p->pending = true;
  }

  pthread_mutex_unlock(&p->lock);

  // one wake for all the frames that came since the main thread last ran.
  if (!atomic_exchange(&told, true)) {
    platform_post(tell, nullptr);
  }
}

void picture_clear(Picture *p) {
  pthread_mutex_lock(&p->lock);
  p->pending = false;
  pthread_mutex_unlock(&p->lock);
  retire(p->texture);
  p->texture = 0;
}

civue_texture picture_texture(Picture *p, uint32_t *width, uint32_t *height) {
  pthread_mutex_lock(&p->lock);

  if (p->pending) {
    civue_texture made = civue_gfx_upload_image(gfx, p->pending_width,
                                                p->pending_height, p->pixels);

    if (made != 0) {
      retire(p->texture);
      p->texture = made;
      p->width = p->pending_width;
      p->height = p->pending_height;
    }

    p->pending = false;
  }

  pthread_mutex_unlock(&p->lock);

  if (p->texture == 0) {
    return 0;
  }

  *width = p->width;
  *height = p->height;
  return p->texture;
}
