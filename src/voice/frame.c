#include "voice/frame.h"

#include <stdlib.h>
#include <string.h>

void frame_fit(uint32_t width, uint32_t height, uint32_t most_wide,
               uint32_t most_tall, uint32_t *out_width,
               uint32_t *out_height) {
  uint64_t wide = width, tall = height;

  if (wide > most_wide) {
    tall = tall * most_wide / wide;
    wide = most_wide;
  }

  if (tall > most_tall) {
    wide = wide * most_tall / tall;
    tall = most_tall;
  }

  *out_width = wide < 2 ? 2 : (uint32_t)wide & ~1u;
  *out_height = tall < 2 ? 2 : (uint32_t)tall & ~1u;
}

size_t frame_i420_size(uint32_t width, uint32_t height) {
  size_t chroma = (size_t)((width + 1) / 2) * ((height + 1) / 2);

  return (size_t)width * height + 2 * chroma;
}

static uint8_t clamp(int v) {
  return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

/* ========================================================================== */
/* scaling: every pixel written is the mean of the ones it covers.            */
/* ========================================================================== */

// where each of `dst` pixels starts among `src` ones, and where the last
// ends. each covers one at least.
static uint32_t *edges_of(uint32_t src, uint32_t dst) {
  uint32_t *edges = malloc(((size_t)dst + 1) * sizeof *edges);

  if (edges == nullptr) {
    return nullptr;
  }

  for (uint32_t i = 0; i <= dst; i++) {
    edges[i] = (uint32_t)((uint64_t)i * src / dst);
  }

  return edges;
}

static uint32_t span_end(const uint32_t *edges, uint32_t i, uint32_t src) {
  uint32_t end = edges[i + 1] > edges[i] ? edges[i + 1] : edges[i] + 1;

  return end > src ? src : end;
}

// one plane of bytes `step` apart, scaled into a plane of `dw` by `dh` with
// no padding.
static bool scale_plane(const uint8_t *src, uint32_t stride, uint32_t step,
                        uint32_t sw, uint32_t sh, uint8_t *dst, uint32_t dw,
                        uint32_t dh, bool mirror) {
  if (sw == dw && sh == dh && step == 1 && !mirror) {
    for (uint32_t y = 0; y < dh; y++) {
      memcpy(dst + (size_t)y * dw, src + (size_t)y * stride, dw);
    }

    return true;
  }

  uint32_t *xs = edges_of(sw, dw), *ys = edges_of(sh, dh);
  uint32_t *sums = malloc((size_t)dw * sizeof *sums);
  bool ok = xs != nullptr && ys != nullptr && sums != nullptr;

  for (uint32_t y = 0; ok && y < dh; y++) {
    uint32_t y0 = ys[y] < sh ? ys[y] : sh - 1, y1 = span_end(ys, y, sh);
    uint8_t *out = dst + (size_t)y * dw;

    memset(sums, 0, (size_t)dw * sizeof *sums);

    for (uint32_t sy = y0; sy < y1; sy++) {
      const uint8_t *row = src + (size_t)sy * stride;

      for (uint32_t x = 0; x < dw; x++) {
        uint32_t x0 = xs[x] < sw ? xs[x] : sw - 1, x1 = span_end(xs, x, sw);
        uint32_t sum = 0;

        for (uint32_t sx = x0; sx < x1; sx++) {
          sum += row[(size_t)sx * step];
        }

        sums[x] += sum;
      }
    }

    for (uint32_t x = 0; x < dw; x++) {
      uint32_t x0 = xs[x] < sw ? xs[x] : sw - 1;
      uint32_t count = (span_end(xs, x, sw) - x0) * (y1 - y0);

      out[mirror ? dw - 1 - x : x] = (uint8_t)((sums[x] + count / 2) / count);
    }
  }

  free(xs);
  free(ys);
  free(sums);
  return ok;
}

/* ========================================================================== */
/* rgb to yuv.                                                                */
/* ========================================================================== */

// two rows of colors, three sums a pixel, into two rows of luma and one of
// each chroma.
static void rows_to_yuv(const uint16_t *top, const uint16_t *bottom,
                        uint32_t width, uint8_t *y0, uint8_t *y1, uint8_t *u,
                        uint8_t *v) {
  for (uint32_t x = 0; x < width; x += 2) {
    int r = 0, g = 0, b = 0;

    for (uint32_t i = 0; i < 2; i++) {
      const uint16_t *a = top + (size_t)(x + i) * 3;
      const uint16_t *c = bottom + (size_t)(x + i) * 3;

      y0[x + i] = (uint8_t)(((66 * a[0] + 129 * a[1] + 25 * a[2] + 128) >> 8) +
                            16);
      y1[x + i] = (uint8_t)(((66 * c[0] + 129 * c[1] + 25 * c[2] + 128) >> 8) +
                            16);
      r += a[0] + c[0], g += a[1] + c[1], b += a[2] + c[2];
    }

    r = (r + 2) >> 2, g = (g + 2) >> 2, b = (b + 2) >> 2;
    u[x / 2] = clamp(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
    v[x / 2] = clamp(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
  }
}

// a row of the picture as colors, each the mean of the pixels it covers of
// the rows from `y0` to `y1`.
static void mean_row(const VideoFrame *f, const uint32_t *xs, uint32_t y0,
                     uint32_t y1, uint32_t width, uint32_t *sums,
                     uint16_t *out) {
  uint32_t red = f->format == FRAME_BGRA ? 2 : 0, blue = 2 - red;
  bool same = f->width == width;

  memset(sums, 0, (size_t)width * 3 * sizeof *sums);

  for (uint32_t sy = y0; sy < y1; sy++) {
    const uint8_t *row = f->planes[0] + (size_t)sy * f->strides[0];

    for (uint32_t x = 0; x < width; x++) {
      uint32_t x0 = same ? x : xs[x] < f->width ? xs[x] : f->width - 1;
      uint32_t x1 = same ? x + 1 : span_end(xs, x, f->width);
      uint32_t *sum = sums + (size_t)x * 3;

      for (uint32_t sx = x0; sx < x1; sx++) {
        const uint8_t *p = row + (size_t)sx * 4;

        sum[0] += p[red], sum[1] += p[1], sum[2] += p[blue];
      }
    }
  }

  for (uint32_t x = 0; x < width; x++) {
    uint32_t x0 = same ? x : xs[x] < f->width ? xs[x] : f->width - 1;
    uint32_t x1 = same ? x + 1 : span_end(xs, x, f->width);
    uint32_t count = (x1 - x0) * (y1 - y0);
    const uint32_t *sum = sums + (size_t)x * 3;
    uint16_t *to = out + (size_t)(f->mirrored ? width - 1 - x : x) * 3;

    to[0] = (uint16_t)((sum[0] + count / 2) / count);
    to[1] = (uint16_t)((sum[1] + count / 2) / count);
    to[2] = (uint16_t)((sum[2] + count / 2) / count);
  }
}

static bool rgb_to_i420(const VideoFrame *f, uint8_t *out, uint32_t width,
                        uint32_t height) {
  uint8_t *luma = out, *u = out + (size_t)width * height;
  uint8_t *v = u + (size_t)(width / 2) * (height / 2);
  uint32_t *xs = edges_of(f->width, width), *ys = edges_of(f->height, height);
  uint32_t *sums = malloc((size_t)width * 3 * sizeof *sums);
  uint16_t *rows = malloc((size_t)width * 6 * sizeof *rows);
  bool ok = xs != nullptr && ys != nullptr && sums != nullptr &&
            rows != nullptr;

  for (uint32_t y = 0; ok && y < height; y += 2) {
    for (uint32_t i = 0; i < 2; i++) {
      uint32_t y0 = ys[y + i] < f->height ? ys[y + i] : f->height - 1;

      mean_row(f, xs, y0, span_end(ys, y + i, f->height), width, sums,
               rows + (size_t)i * width * 3);
    }

    rows_to_yuv(rows, rows + (size_t)width * 3, width,
                luma + (size_t)y * width, luma + (size_t)(y + 1) * width,
                u + (size_t)(y / 2) * (width / 2),
                v + (size_t)(y / 2) * (width / 2));
  }

  free(xs);
  free(ys);
  free(sums);
  free(rows);
  return ok;
}

/* ========================================================================== */
/* yuv to yuv.                                                                */
/* ========================================================================== */

// brings an i420 picture to bt.601 in the studio range.
static void settle(uint8_t *out, uint32_t width, uint32_t height, bool bt709,
                   bool full_range) {
  uint8_t *luma = out, *u = out + (size_t)width * height;
  uint8_t *v = u + (size_t)(width / 2) * (height / 2);
  size_t chromas = (size_t)(width / 2) * (height / 2);

  if (full_range) {
    for (size_t i = 0; i < (size_t)width * height; i++) {
      luma[i] = (uint8_t)(16 + (luma[i] * 219 + 127) / 255);
    }

    for (size_t i = 0; i < chromas; i++) {
      u[i] = (uint8_t)(128 + ((u[i] - 128) * 224) / 255);
      v[i] = (uint8_t)(128 + ((v[i] - 128) * 224) / 255);
    }
  }

  if (!bt709) {
    return;
  }

  // the same colors with bt.601's weights, in 16.16.
  for (uint32_t y = 0; y < height; y++) {
    for (uint32_t x = 0; x < width; x++) {
      size_t at = (size_t)(y / 2) * (width / 2) + x / 2;
      int cb = u[at] - 128, cr = v[at] - 128;
      uint8_t *p = luma + (size_t)y * width + x;

      *p = clamp(*p + ((6509 * cb + 12563 * cr + 32768) >> 16));
    }
  }

  for (size_t i = 0; i < chromas; i++) {
    int cb = u[i] - 128, cr = v[i] - 128;

    u[i] = clamp(128 + ((64871 * cb - 7252 * cr + 32768) >> 16));
    v[i] = clamp(128 + ((-4748 * cb + 64448 * cr + 32768) >> 16));
  }
}

static bool yuv_to_i420(const VideoFrame *f, uint8_t *out, uint32_t width,
                        uint32_t height) {
  uint8_t *u = out + (size_t)width * height;
  uint8_t *v = u + (size_t)(width / 2) * (height / 2);
  uint32_t half_wide = (f->width + 1) / 2, half_tall = (f->height + 1) / 2;
  bool ok = false, flip = f->mirrored;

  switch (f->format) {
    case FRAME_I420:
      ok = scale_plane(f->planes[0], f->strides[0], 1, f->width, f->height,
                       out, width, height, flip) &&
           scale_plane(f->planes[1], f->strides[1], 1, half_wide, half_tall, u,
                       width / 2, height / 2, flip) &&
           scale_plane(f->planes[2], f->strides[2], 1, half_wide, half_tall, v,
                       width / 2, height / 2, flip);
      break;
    case FRAME_NV12:
      ok = scale_plane(f->planes[0], f->strides[0], 1, f->width, f->height,
                       out, width, height, flip) &&
           scale_plane(f->planes[1], f->strides[1], 2, half_wide, half_tall, u,
                       width / 2, height / 2, flip) &&
           scale_plane(f->planes[1] + 1, f->strides[1], 2, half_wide,
                       half_tall, v, width / 2, height / 2, flip);
      break;
    case FRAME_YUY2:
      ok = scale_plane(f->planes[0], f->strides[0], 2, f->width, f->height,
                       out, width, height, flip) &&
           scale_plane(f->planes[0] + 1, f->strides[0], 4, half_wide,
                       f->height, u, width / 2, height / 2, flip) &&
           scale_plane(f->planes[0] + 3, f->strides[0], 4, half_wide,
                       f->height, v, width / 2, height / 2, flip);
      break;
    default:
      break;
  }

  if (ok) {
    settle(out, width, height, f->bt709, f->full_range);
  }

  return ok;
}

bool frame_to_i420(const VideoFrame *f, uint8_t *out, uint32_t width,
                   uint32_t height) {
  if (f->planes[0] == nullptr || f->width == 0 || f->height == 0 ||
      width < 2 || height < 2 || (width | height) & 1) {
    return false;
  }

  if (f->format == FRAME_BGRA || f->format == FRAME_RGBA) {
    return rgb_to_i420(f, out, width, height);
  }

  return yuv_to_i420(f, out, width, height);
}

/* ========================================================================== */
/* yuv to rgb.                                                                */
/* ========================================================================== */

// how a yuv reads, in 18.14.
typedef struct {
  int luma, floor, red, green_u, green_v, blue;
} Matrix;

static Matrix matrix_of(const VideoFrame *f) {
  double kr = f->bt709 ? 0.2126 : 0.299, kb = f->bt709 ? 0.0722 : 0.114;
  double kg = 1 - kr - kb;
  double luma = f->full_range ? 1 : 255.0 / 219;
  double chroma = f->full_range ? 1 : 255.0 / 224;

  return (Matrix){
    .luma = (int)(luma * 16384 + 0.5),
    .floor = f->full_range ? 0 : 16,
    .red = (int)(2 * (1 - kr) * chroma * 16384 + 0.5),
    .green_u = (int)(2 * kb * (1 - kb) / kg * chroma * 16384 + 0.5),
    .green_v = (int)(2 * kr * (1 - kr) / kg * chroma * 16384 + 0.5),
    .blue = (int)(2 * (1 - kb) * chroma * 16384 + 0.5),
  };
}

static void pixel(const Matrix *m, uint8_t *out, int y, int u, int v) {
  int c = (y - m->floor) * m->luma + 8192;
  int d = u - 128, e = v - 128;

  out[0] = clamp((c + m->red * e) >> 14);
  out[1] = clamp((c - m->green_u * d - m->green_v * e) >> 14);
  out[2] = clamp((c + m->blue * d) >> 14);
  out[3] = 255;
}

bool frame_to_rgba(const VideoFrame *f, uint8_t *out, uint32_t stride) {
  if (f->planes[0] == nullptr) {
    return false;
  }

  Matrix m = matrix_of(f);

  for (uint32_t y = 0; y < f->height; y++) {
    const uint8_t *row = f->planes[0] + (size_t)y * f->strides[0];
    uint8_t *to = out + (size_t)y * stride;

    switch (f->format) {
      case FRAME_RGBA:
        memcpy(to, row, (size_t)f->width * 4);
        break;
      case FRAME_BGRA:
        for (uint32_t x = 0; x < f->width; x++) {
          to[x * 4] = row[x * 4 + 2], to[x * 4 + 1] = row[x * 4 + 1];
          to[x * 4 + 2] = row[x * 4], to[x * 4 + 3] = 255;
        }

        break;
      case FRAME_I420: {
        const uint8_t *u = f->planes[1] + (size_t)(y / 2) * f->strides[1];
        const uint8_t *v = f->planes[2] + (size_t)(y / 2) * f->strides[2];

        for (uint32_t x = 0; x < f->width; x++) {
          pixel(&m, to + (size_t)x * 4, row[x], u[x / 2], v[x / 2]);
        }

        break;
      }
      case FRAME_NV12: {
        const uint8_t *uv = f->planes[1] + (size_t)(y / 2) * f->strides[1];

        for (uint32_t x = 0; x < f->width; x++) {
          pixel(&m, to + (size_t)x * 4, row[x], uv[x & ~1u], uv[x | 1]);
        }

        break;
      }
      case FRAME_YUY2:
        for (uint32_t x = 0; x < f->width; x++) {
          const uint8_t *pair = row + (size_t)(x & ~1u) * 2;

          pixel(&m, to + (size_t)x * 4, row[(size_t)x * 2], pair[1], pair[3]);
        }

        break;
    }
  }

  return true;
}
