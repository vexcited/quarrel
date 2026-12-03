#include "lottie.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <thorvg_capi.h>

constexpr double FPS_MIN = 30;
constexpr double SIDE_MAX = 4096;
// as civue sizes the frames of a gif: smaller than this, the first frame
// alone is better than a smudge.
constexpr double SIDE_MIN = 64;
constexpr double FRAMES_MAX = 1 << 16;

void lottie_init(void) {
  tvg_engine_init(0);
}

void lottie_term(void) {
  tvg_engine_term();
}

static bool is_json(const uint8_t *bytes, size_t len) {
  for (size_t i = 0; i < len; i++) {
    switch (bytes[i]) {
      case '{':
        return true;
      case ' ':
      case '\t':
      case '\r':
      case '\n':
        continue;
      default:
        return false;
    }
  }

  return false;
}

static bool draw(Tvg_Canvas canvas, Tvg_Animation animation, float at) {
  // the frame it is at already is refused, and is the one wanted.
  tvg_animation_set_frame(animation, at);
  tvg_canvas_update(canvas);
  return tvg_canvas_draw(canvas, true) == TVG_RESULT_SUCCESS &&
         tvg_canvas_sync(canvas) == TVG_RESULT_SUCCESS;
}

bool lottie_frames(void *, const void *bytes, size_t len,
                   uint32_t max_pixels, size_t max_bytes, civue_frames *out) {
  if (len > UINT32_MAX || !is_json(bytes, len)) {
    return false;
  }

  Tvg_Animation animation = tvg_lottie_animation_new();
  Tvg_Paint picture = tvg_animation_get_picture(animation);
  float width = 0, height = 0, total = 0, duration = 0;

  if (tvg_picture_load_data(picture, bytes, (uint32_t)len, "lottie+json",
                            nullptr, true) != TVG_RESULT_SUCCESS ||
      tvg_picture_get_size(picture, &width, &height) != TVG_RESULT_SUCCESS ||
      width < 1 || height < 1) {
    tvg_animation_del(animation);
    return false;
  }

  tvg_animation_get_total_frame(animation, &total);
  tvg_animation_get_duration(animation, &duration);

  double longest = fmax(width, height);
  double scale = fmin(max_pixels ? max_pixels : longest, SIDE_MAX) / longest;
  double fps = duration > 0 ? total / duration : 0;
  uint32_t step = 1, count = 1;

  if (max_bytes > 0 && total >= 2 && total <= FRAMES_MAX && fps > 0) {
    double frame = width * height * scale * scale * 4, fit = scale;

    step = frame * total > max_bytes && fps / 2 >= FPS_MIN ? 2 : 1;
    count = (uint32_t)ceil(total / step);

    if (frame * count > max_bytes) {
      fit *= sqrt(max_bytes / (frame * count));
    }

    if (longest * fit >= fmin(longest * scale, SIDE_MIN)) {
      scale = fit;
    }
    else {
      step = count = 1;
    }
  }

  uint32_t w = (uint32_t)fmax(round(width * scale), 1);
  uint32_t h = (uint32_t)fmax(round(height * scale), 1);
  size_t frame = (size_t)w * h * 4;
  uint8_t *rgba = malloc(frame * count);
  uint32_t *target = malloc(frame);
  float *delays = count > 1 ? malloc(count * sizeof(float)) : nullptr;
  Tvg_Canvas canvas = tvg_swcanvas_create(TVG_ENGINE_OPTION_NONE);
  // little endian, as rgba8 in memory.
  bool ok =
    rgba && target && (count == 1 || delays) && canvas &&
    tvg_swcanvas_set_target(canvas, target, w, w, h,
                            TVG_COLORSPACE_ABGR8888) == TVG_RESULT_SUCCESS &&
    tvg_picture_set_size(picture, (float)w, (float)h) == TVG_RESULT_SUCCESS &&
    tvg_canvas_add(canvas, picture) == TVG_RESULT_SUCCESS;

  for (uint32_t i = 0; ok && i < count; i++) {
    if ((ok = draw(canvas, animation, (float)(i * step)))) {
      memcpy(rgba + i * frame, target, frame);
    }

    if (delays) {
      delays[i] = (float)(step / fps);
    }
  }

  // the canvas lets go of the picture before the animation frees it.
  if (canvas) {
    tvg_canvas_destroy(canvas);
  }

  tvg_animation_del(animation);
  free(target);

  if (!ok) {
    free(rgba);
    free(delays);
    return false;
  }

  *out = (civue_frames){rgba, delays, w, h, count};
  return true;
}
