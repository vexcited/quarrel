#include "media.h"

#include <math.h>
#include <stdcountof.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <civue/dsl.h>

#include "components.h"
#include "discord/cdn.h"
#include "http.h"
#include "videos.h"
#include "widgets.h"

/* ========================================================================== */
/* what follows comes from discord's client: its media mosaic, its lazy       */
/* image, its video player and its media viewer, with their stylesheets.      */
/* ========================================================================== */

// a player not drawn for this long is let go.
constexpr double PLAYER_KEEP = 1.5;
// the controls hide once the pointer stopped this long over a playing video,
// in the chat and in the viewer.
constexpr double CONTROLS_LINGER = 3;
constexpr double CONTROLS_LINGER_VIEWER = 1;
constexpr float CONTROLS_HEIGHT = 32;
// narrower than this, a video's controls leave its time out.
constexpr float CONTROLS_TIME_MIN = 250;
// how much a click zooms an image in the viewer, and how far a press may
// move and still be a click that zooms back out.
constexpr float ZOOM = 2.5f;
constexpr float ZOOM_CLICK = 20;
// the sizes kept of media discord gave none for, the oldest replaced first.
constexpr uint32_t SEEN_MOST = 512;

typedef struct {
  uint64_t key;
  uint32_t width, height;
  bool failed;
} Seen;

typedef struct {
  civue_id id;
  Snowflake message_id;
  civue_video *video;
  double used_at;
} Player;

// what the viewer holds of a media, its strings its own.
typedef struct {
  MediaItem item;
  char *strings[4];
} Held;

struct Media {
  CIVUE_VEC(Player) players;

  // the viewer: what it goes through, the one shown, and who sent them.
  Held *held;
  size_t count, index;
  Snowflake message_id, author_id, guild_id;
  char author[128];
  int64_t sent_at;
  // an image zoomed in, and where its top left is.
  bool zoomed;
  civue_vec2 pan;
  // how many times it opened, to come in each time.
  uint32_t opens;
  // the menu a right click opened over the media, and where.
  bool menu_open;
  civue_vec2 menu_at;

  // the player over the whole screen, 0 for none. the window went fullscreen
  // for it when it was not already, and was seen so.
  civue_id full_id;
  bool made_full, seen_full;

  Seen seen[SEEN_MOST];
  uint32_t next_seen;
  // bumped by what was seen, for the memos of the messages that show it.
  uint64_t seen_version;
};

static struct Media *media_of(App *app) {
  if (app->media == nullptr) {
    app->media = calloc(1, sizeof *app->media);
  }

  return app->media;
}

/* ========================================================================== */
/* players.                                                                   */
/* ========================================================================== */

static Player *player_find(App *app, civue_id id) {
  struct Media *m = media_of(app);

  for (uint32_t i = 0; i < m->players.len; i++) {
    if (m->players.v[i].id == id) {
      return &m->players.v[i];
    }
  }

  return nullptr;
}

// the player of `id`, made for `url` when there is none. null where the
// system plays nothing. a pointer good until the next player is made.
static Player *player_of(App *app, civue_id id, Snowflake message_id,
                         const char *url, const civue_video_options *o) {
  struct Media *m = media_of(app);
  Player *p = player_find(app, id);

  if (p == nullptr) {
    civue_video_options with = *o;
    with.source = videos_source();
    civue_video *video = civue_video_new(url, &with);

    if (video == nullptr) {
      return nullptr;
    }

    if (m->players.len == m->players.cap) {
      m->players.cap = m->players.cap ? m->players.cap * 2 : 8;
      m->players.v =
        realloc(m->players.v, m->players.cap * sizeof *m->players.v);
    }

    p = &m->players.v[m->players.len++];
    *p = (Player){.id = id, .message_id = message_id, .video = video};
  }

  p->used_at = civue_ui_current()->now;
  return p;
}

// what a player shows now. a length the system guessed, as it does for an
// ogg it streams, is never shorter than what played.
static civue_video_info video_frame(civue_ui *ui, civue_video *video) {
  civue_video_info v = civue_video_frame(ui, video);

  if (v.duration > 0 && v.time > v.duration) {
    v.duration = v.time;
  }

  return v;
}

static void player_drop(App *app, civue_id id) {
  struct Media *m = media_of(app);

  for (uint32_t i = 0; i < m->players.len; i++) {
    if (m->players.v[i].id == id) {
      civue_video_free(m->players.v[i].video);
      m->players.v[i] = m->players.v[--m->players.len];
      return;
    }
  }
}

static void fullscreen_enter(App *app, civue_id player) {
  civue_ui *ui = civue_ui_current();
  struct Media *m = media_of(app);

  m->full_id = player;
  m->seen_full = false;
  // a window the user made fullscreen stays so after.
  m->made_full = !ui->window_fullscreen;
  ui->toggle_fullscreen = m->made_full;
  // space goes to the video, not to the composer.
  ui->focus = 0;
}

static void fullscreen_leave(App *app) {
  civue_ui *ui = civue_ui_current();
  struct Media *m = media_of(app);

  if (m->made_full && ui->window_fullscreen) {
    ui->toggle_fullscreen = true;
  }

  m->full_id = 0;
  m->made_full = m->seen_full = false;
}

uint64_t media_live(App *app, Snowflake message_id) {
  struct Media *m = media_of(app);

  for (uint32_t i = 0; i < m->players.len; i++) {
    if (m->players.v[i].message_id == message_id) {
      return civue_ui_current()->frames << 20 ^ m->seen_version;
    }
  }

  return m->seen_version;
}

void media_sweep(App *app) {
  struct Media *m = media_of(app);
  civue_ui *ui = civue_ui_current();

  if (ui->rerun) {
    return;
  }

  for (uint32_t i = 0; i < m->players.len;) {
    if (ui->now - m->players.v[i].used_at > PLAYER_KEEP) {
      civue_video_free(m->players.v[i].video);
      m->players.v[i] = m->players.v[--m->players.len];
    }
    else {
      i++;
    }
  }
}

/* ========================================================================== */
/* sizes seen of media discord gave none for.                                 */
/* ========================================================================== */

static uint32_t longest(uint32_t w, uint32_t h) {
  return w > h ? w : h;
}

// an url without the query that signs it, which changes while the file does
// not.
static uint64_t seen_key(const char *url) {
  return civue_hash(url, strcspn(url, "?#"));
}

static Seen *seen_find(struct Media *m, uint64_t key) {
  for (uint32_t i = 0; i < SEEN_MOST; i++) {
    if (m->seen[i].key == key) {
      return &m->seen[i];
    }
  }

  return nullptr;
}

MediaSeen media_seen(App *app, const char *url) {
  Seen *s = url ? seen_find(media_of(app), seen_key(url)) : nullptr;

  return s ? (MediaSeen){s->width, s->height, s->failed} : (MediaSeen){};
}

// what a frame saw of `url`. a picture may come smaller than it is, so only
// a larger size is kept: what was shown at it never shrinks it again.
static void seen_put(App *app, const char *url, uint32_t width,
                     uint32_t height, bool failed) {
  struct Media *m = media_of(app);

  if (url == nullptr || (!failed && (width == 0 || height == 0))) {
    return;
  }

  uint64_t key = seen_key(url);
  Seen *s = seen_find(m, key);

  if (s && (s->failed || (!failed && longest(width, height) <=
                                       longest(s->width, s->height)))) {
    return;
  }

  if (s == nullptr) {
    s = &m->seen[m->next_seen];
    m->next_seen = (m->next_seen + 1) % SEEN_MOST;
  }

  *s = (Seen){key, width, height, failed};
  m->seen_version++;
  civue_request_repaint(civue_ui_current());
}

/* ========================================================================== */
/* pictures.                                                                  */
/* ========================================================================== */

// gifs move while the window is focused, as with discord's default of
// playing them on its own.
static bool moving(void) {
  return civue_ui_current()->window_focused;
}

// the picture of `item` for `w` by `h` points: the media proxy's still of a
// video, every frame of an animated image that plays. a picture discord gave
// no size for is one the proxy may not read, it comes from the file.
static void picture_url(char out[static CDN_URL_MAX], const MediaItem *item,
                        float w, float h, bool playing) {
  civue_ui *ui = civue_ui_current();
  const char *from = item->kind == MEDIA_IMAGE ? item->proxy_url : item->poster;
  uint32_t pw = (uint32_t)fminf(ceilf(w * ui->scale), 4096);
  uint32_t ph = (uint32_t)fminf(ceilf(h * ui->scale), 4096);

  if (item->kind == MEDIA_IMAGE && item->unsized && item->url &&
      strlen(item->url) < CDN_URL_MAX) {
    strcpy(out, item->url);
    return;
  }

  from = from ? from : item->kind == MEDIA_IMAGE ? item->url : nullptr;

  if (item->kind == MEDIA_IMAGE && item->animated && playing) {
    cdn_media_animated(out, from, pw, ph);
  }
  else {
    cdn_media(out, from, pw, ph);
  }
}

// `w` by `h` scaled to fit in `max`, larger only when `grow`.
static civue_vec2 fit(uint32_t w, uint32_t h, civue_vec2 max, bool grow) {
  double fw = w ? w : max.x, fh = h ? h : max.y;
  double scale = fmin(max.x / fw, max.y / fh);

  scale = grow ? scale : fmin(scale, 1);
  return point(fmax(round(fw * scale), 1), fmax(round(fh * scale), 1));
}

// the uvs that cut the middle of a `w` by `h` picture to the shape of `r`.
static void cover(civue_rect r, uint32_t w, uint32_t h, float uv[4]) {
  float shape = (float)(civue_rect_h(r) / civue_rect_w(r));
  float kept = shape * (float)w / (float)h;
  float cut_y = kept < 1 ? (1 - kept) / 2 : 0;
  float cut_x = kept > 1 ? (1 - 1 / kept) / 2 : 0;

  uv[0] = cut_x;
  uv[1] = cut_y;
  uv[2] = 1 - cut_x;
  uv[3] = 1 - cut_y;
}

// the picture over `r`, cut to its shape, decoded `pixels` on its longest
// side or as large as `r` when 0.
static civue_image_info picture_at(App *app, const char *url, civue_rect r,
                                   float radius, bool animated,
                                   uint32_t pixels) {
  civue_ui *ui = civue_ui_current();
  double side = fmax(civue_rect_w(r), civue_rect_h(r));

  pixels = pixels ? pixels : (uint32_t)fmin(ceil(side * ui->scale), 4096);

  civue_image_info image =
    animated ? civue_images_get_animated(app->images, ui, url, pixels)
             : civue_images_get(app->images, ui, url, pixels);
  float uv[4];

  if (image.state == CIVUE_IMAGE_READY && image.height != 0) {
    cover(r, image.width, image.height, uv);
    civue_image(ui, image.texture, r, uv, 1, radius, false);
  }

  return image;
}

// false while it loads.
static bool picture(App *app, const char *url, civue_rect r, float radius,
                    bool animated) {
  civue_image_info image = picture_at(app, url, r, radius, animated, 0);

  return image.state == CIVUE_IMAGE_READY && image.height != 0;
}

// the picture of an image `item` from `url`. the size of one discord gave
// none for is learnt from it, and one the media proxy failed comes from the
// file.
static bool item_picture(App *app, const MediaItem *item, const char *url,
                         civue_rect r, float radius, bool animated,
                         uint32_t pixels) {
  civue_image_info image = picture_at(app, url, r, radius, animated, pixels);

  if (item->unsized) {
    seen_put(app, item->url, image.width, image.height,
             image.state == CIVUE_IMAGE_FAILED);
  }
  else if (image.state == CIVUE_IMAGE_FAILED && item->url) {
    image = picture_at(app, item->url, r, radius, animated, pixels);
  }

  return image.state == CIVUE_IMAGE_READY && image.height != 0;
}

// what a player shows of a video discord gave no size for.
static void video_seen(App *app, const MediaItem *item,
                       const civue_video_info *v) {
  if (item->unsized) {
    seen_put(app, item->url, v->width, v->height, false);
  }
}

// a video's picture over `r`, cut to its shape.
static void frame_of(const civue_video_info *v, civue_rect r, float radius) {
  float uv[4];

  if (v->texture == 0 || v->width == 0 || v->height == 0) {
    return;
  }

  cover(r, v->width, v->height, uv);
  civue_image(civue_ui_current(), v->texture, r, uv, 1, radius, false);
}

// the pointer is over `r`, where it is not clipped away.
static bool over(civue_rect r) {
  civue_ui *ui = civue_ui_current();

  return ui->input.has_mouse && civue_rect_contains(r, ui->input.mouse) &&
         civue_rect_contains(civue_clip_rect(ui), ui->input.mouse);
}

/* ========================================================================== */
/* a video's controls.                                                        */
/* ========================================================================== */

// "1:05", or "01:05" for a video of ten minutes or more, as long as `as`.
static void format_time(double seconds, double as, char *out, size_t cap) {
  long s = seconds > 0 && isfinite(seconds) ? (long)seconds : 0;
  long longest = as > 0 && isfinite(as) ? (long)as : s;

  if (longest >= 3600) {
    snprintf(out, cap, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
  }
  else if (longest >= 600) {
    snprintf(out, cap, "%02ld:%02ld", s / 60, s % 60);
  }
  else {
    snprintf(out, cap, "%ld:%02ld", s / 60, s % 60);
  }
}

static bool glyph_button(civue_id id, civue_icon glyph_icon, civue_color color,
                         civue_color hot) {
  bool pressed = false;

  div(key(id), flex, items_center, justify_center, flex_shrink_0, size(8),
      text_color(color), hover(text_color(hot)), cursor_pointer) {
    pressed = button().activated;
    civue_node_icon(civue_ui_current(), glyph_icon,
                    &CIVUE_NODE_STYLE(.w = civue_px(24), .h = civue_px(24)));
  }

  return pressed;
}

static bool control_button(civue_id id, civue_icon glyph_icon) {
  return glyph_button(id, glyph_icon, rgb(0xdbdbde), CIVUE_WHITE);
}

// where a seek went, shown until the player gets there.
typedef struct {
  double to, until;
} Seeking;

// a slider over the open node, known by `id`, that seeks `video`, which is
// null before it plays. answers where the video is shown to be.
static double seeking(civue_id id, civue_video *video,
                      const civue_video_info *v, bool *hot) {
  civue_ui *ui = civue_ui_current();
  Seeking *s = civue_memory(ui, id_in(id, "seeking"), sizeof *s, nullptr);
  double length = v->duration > 0 ? v->duration : 1;

  if (fabs(v->time - s->to) < .25) {
    s->until = 0;
  }

  // the time lags a drag, every frame would seek again from it otherwise.
  double at = ui->now < s->until ? s->to : v->time;
  civue_slider_state state = slider(at, 0, length, 0, 0);

  if (state.changed && video && v->duration > 0) {
    civue_video_seek(video, state.value);
    at = s->to = state.value;
    s->until = ui->now + 2;
  }

  if (state.response.dragging && ui->now < s->until) {
    s->until = ui->now + 2;
  }

  *hot = state.response.hovered || state.response.dragging;
  return at;
}

// the bar a video seeks with: what played, what loaded and what is left.
static void seek_bar(App *app, civue_id id, civue_video *video,
                     const civue_video_info *v) {
  const Look *k = &app->look;
  double length = v->duration > 0 ? v->duration : 1;

  div(key(id), flex_1, min_w(0), h(8), flex, items_center, px(1),
      cursor_pointer) {
    bool hot;
    double at = seeking(id, video, v, &hot);
    civue_rect track = content();
    double mid = (track.y0 + track.y1) / 2;
    double span = track.x1 - track.x0;
    double played = track.x0 + fmin(at / length, 1) * span;
    double loaded = track.x0 + fmin(v->buffered / length, 1) * span;
    float grab =
      civue_animate(civue_ui_current(), id_in(id, "grab"), hot ? 5 : 0, .25f);

    fill(civue_rect_from(track.x0, mid - 3, track.x1, mid + 3),
         rgba(0x9799a14d), 3);
    fill(civue_rect_from(track.x0, mid - 3, loaded, mid + 3), rgba(0xffffff4d),
         3);
    fill(civue_rect_from(track.x0, mid - 3, played, mid + 3), k->primary, 3);

    if (grab > .5f) {
      fill(
        civue_rect_from(played - grab, mid - grab, played + grab, mid + grab),
        CIVUE_WHITE, grab);
    }
  }
}

// the volume: a press mutes, the slider beside it shows while hovered.
// `video` is null before it plays, when it does nothing.
static void volume(civue_id id, civue_video *video, const civue_video_info *v,
                   civue_color color, civue_color hot) {
  civue_ui *ui = civue_ui_current();
  bool *open = civue_memory(ui, id_in(id, "open"), sizeof *open, nullptr);
  bool silent = v->muted || v->volume <= 0;

  div(key(id), flex, items_center, flex_shrink_0) {
    if (*open && video) {
      div(key(id_in(id, "slider")), w(px(64)), h(8), ml(1), flex, items_center,
          cursor_pointer) {
        float level = v->muted ? 0 : v->volume;
        civue_slider_state s = slider(level, 0, 1, 0, .01);

        if (s.changed) {
          level = (float)s.value;
          civue_video_set_volume(video, level);
          civue_video_set_muted(video, level <= 0);
        }

        civue_rect track = content();
        double mid = (track.y0 + track.y1) / 2;
        double x = track.x0 + level * (track.x1 - track.x0);

        fill(civue_rect_from(track.x0, mid - 3, track.x1, mid + 3),
             rgba(0x9799a14d), 3);
        fill(civue_rect_from(track.x0, mid - 3, x, mid + 3), hot, 3);
      }
    }

    civue_icon glyph_icon = silent            ? CIVUE_ICON(mingcute, volume_mute_fill)
                            : v->volume < .5f ? CIVUE_ICON(mingcute, volume_low_fill)
                                              : CIVUE_ICON(mingcute, volume_fill);

    if (glyph_button(id_in(id, "button"), glyph_icon, color, hot) && video) {
      civue_video_set_muted(video, !silent);

      if (silent && v->volume <= 0) {
        civue_video_set_volume(video, 1);
      }
    }

    *open = over(here());
  }
}

static void toggle_play(civue_video *video, const civue_video_info *v) {
  if (v->playing) {
    civue_video_pause(video);
  }
  else {
    civue_video_play(video);
  }
}

// play, the time, the bar, the volume and the button that takes the screen,
// or gives it back when `full`, along the bottom of the open node. true when
// that button was pressed.
static bool controls(App *app, civue_id id, civue_video *video,
                     const civue_video_info *v, bool full, float radius) {
  bool toggled = false;
  char now[16], total[16], line[40];

  format_time(v->time, v->duration, now, sizeof now);

  if (v->duration > 0) {
    format_time(v->duration, v->duration, total, sizeof total);
  }
  else {
    snprintf(total, sizeof total, "-:--");
  }

  snprintf(line, sizeof line, "%s/%s", now, total);

  div(key(id), absolute, left(0), bottom(0), w(full), h(px(CONTROLS_HEIGHT)),
      flex, items_center, gap(1), px(1), bg(rgba(0x00000099)),
      style(.radius = {civue_px(0), civue_px(0), civue_px(radius),
                       civue_px(radius)})) {
    // a press on the bar is not one on the video under it.
    button();

    civue_icon state = v->ended     ? CIVUE_ICON(mingcute, refresh_anticlockwise_1_fill)
                       : v->playing ? CIVUE_ICON(mingcute, pause_fill)
                                    : CIVUE_ICON(mingcute, play_fill);

    if (control_button(id_in(id, "play"), state)) {
      toggle_play(video, v);
    }

    if (civue_rect_w(here()) > CONTROLS_TIME_MIN) {
      text(line, flex_shrink_0, mx(1), font_mono, text_size(px(12)),
           line_height(px(16)), text_color(CIVUE_WHITE));
    }

    seek_bar(app, id_in(id, "seek"), video, v);
    volume(id_in(id, "volume"), video, v, rgb(0xdbdbde), CIVUE_WHITE);

    toggled = control_button(id_in(id, "fullscreen"),
                             full ? CIVUE_ICON(mingcute, fullscreen_exit_fill)
                                  : CIVUE_ICON(mingcute, fullscreen_fill));
  }

  return toggled;
}

// whether the controls of a video over `r` show: while it is paused, and
// while the pointer moves over it.
static bool controls_shown(civue_id id, civue_rect r, const civue_video_info *v,
                           double linger) {
  civue_ui *ui = civue_ui_current();
  double *moved = civue_memory(ui, id_in(id, "moved"), sizeof *moved, nullptr);
  bool hovered = over(r);

  if (hovered && (civue_pointer_moved(ui) || *moved == 0)) {
    *moved = ui->now;
  }

  if (!v->playing || v->ended) {
    return true;
  }

  bool shown = hovered && ui->now - *moved < linger;

  if (shown) {
    civue_request_repaint_after(ui, linger - (ui->now - *moved) + .01);
  }

  return shown;
}

/* ========================================================================== */
/* sounds: discord's audio attachment, and its voice message.                 */
/* ========================================================================== */

constexpr float AUDIO_WIDTH = 432;
constexpr float VOICE_WIDTH = 400;
// a voice message's bars, the room between them, and how tall they get.
constexpr float WAVE_BAR = 3;
constexpr float WAVE_GAP = 2;
constexpr float WAVE_HEIGHT = 24;
// how often the time moves while a sound plays, no picture waking the
// window.
constexpr double AUDIO_TICK = .25;

// a voice message's loudness as bars, those played lit. a press seeks.
static void waveform(App *app, civue_id id, civue_video *video,
                     const civue_video_info *v, const MediaAudio *a) {
  const Look *k = &app->look;

  div(key(id), flex_1, min_w(0), h(px(WAVE_HEIGHT)), cursor_pointer) {
    bool hot;
    double at = seeking(id, video, v, &hot);
    double played = v->duration > 0 ? at / v->duration : 0;
    civue_rect r = content();
    double mid = (r.y0 + r.y1) / 2;
    size_t bars = (size_t)fmax(
      floor((civue_rect_w(r) + WAVE_GAP) / (WAVE_BAR + WAVE_GAP)), 1);

    for (size_t i = 0; i < bars; i++) {
      // the loudest of what the bar stands for.
      size_t from = i * a->nwaveform / bars;
      size_t to = (i + 1) * a->nwaveform / bars;
      uint8_t loud = 0;

      for (size_t j = from; j < a->nwaveform && (j < to || j == from); j++) {
        loud = a->waveform[j] > loud ? a->waveform[j] : loud;
      }

      double height = fmax(WAVE_BAR, loud / 255.0 * WAVE_HEIGHT);
      double x = r.x0 + (double)i * (WAVE_BAR + WAVE_GAP);
      bool lit = ((double)i + .5) / (double)bars <= played;

      fill(civue_rect_from(x, mid - height / 2, x + WAVE_BAR, mid + height / 2),
           lit ? k->strong : hot ? k->muted : k->faint, WAVE_BAR / 2);
    }
  }
}

// a pill with play, the waveform, the time and the volume. true when play
// was pressed.
static bool voice_message(App *app, civue_id id, civue_video *video,
                          const civue_video_info *v, const MediaAudio *a) {
  const Look *k = &app->look;
  bool play = false;
  char time[16];

  // its length until it plays.
  format_time(v->playing || v->time > 0 ? v->time : v->duration, v->duration,
              time, sizeof time);

  div(flex, items_center, gap(2), w(full), h(px(56)), px(3), rounded(full),
      bg(k->surface), border(1), border_color(k->border)) {
    div(key(id_in(id, "play")), flex, items_center, justify_center,
        flex_shrink_0, size(8), rounded(full), bg(k->primary),
        hover(bg(k->primary_hover)), text_color(k->on_primary),
        cursor_pointer) {
      play = button().activated;
      civue_node_icon(civue_ui_current(),
                      v->playing ? CIVUE_ICON(mingcute, pause_fill)
                                 : CIVUE_ICON(mingcute, play_fill),
                      &CIVUE_NODE_STYLE(.w = civue_px(18), .h = civue_px(18)));
    }

    if (v->state == CIVUE_VIDEO_FAILED) {
      text("This cannot be played here.", flex_1, truncate,
           text_size(px(13)), text_color(k->muted));
    }
    else {
      waveform(app, id_in(id, "wave"), video, v, a);
    }

    text(time, flex_shrink_0, font_mono, text_size(px(12)),
         line_height(px(16)), text_color(k->muted));
    volume(id_in(id, "volume"), video, v, k->subtle, k->strong);
  }

  return play;
}

// the file's name and size over a bar with play, the time, the seek bar and
// the volume. true when play was pressed.
static bool audio_card(App *app, civue_id id, civue_video *video,
                       const civue_video_info *v, const MediaAudio *a) {
  const Look *k = &app->look;
  bool play = false;
  char size[32], now[16], total[16], line[40];

  format_bytes(a->size, size, sizeof size);
  format_time(v->time, v->duration, now, sizeof now);

  if (v->duration > 0) {
    format_time(v->duration, v->duration, total, sizeof total);
  }
  else {
    snprintf(total, sizeof total, "-:--");
  }

  snprintf(line, sizeof line, "%s/%s", now, total);

  div(flex, flex_col, gap(2), w(full), p(4), rounded(lg), bg(k->surface),
      border(1), border_color(k->border)) {
    div(flex, items_center, gap(2), min_w(0)) {
      icon(mingcute, music_fill, size(8), flex_shrink_0,
           text_color(k->subtle));

      div(flex, flex_col, flex_1, min_w(0)) {
        div(key(id_in(id, "name")), text_color(k->link), cursor_pointer) {
          if (button().activated && a->url) {
            civue_open_url(a->url);
          }

          text(a->filename ? a->filename : "audio", truncate);
        }

        text(size, text_size(px(12)), line_height(px(16)),
             text_color(k->muted));
      }
    }

    div(flex, items_center, gap(1), h(px(CONTROLS_HEIGHT)), px(1),
        rounded(md), bg(rgba(0x00000099))) {
      civue_icon state = v->ended     ? CIVUE_ICON(mingcute, refresh_anticlockwise_1_fill)
                         : v->playing ? CIVUE_ICON(mingcute, pause_fill)
                                      : CIVUE_ICON(mingcute, play_fill);

      play = control_button(id_in(id, "play"), state);

      if (v->state == CIVUE_VIDEO_FAILED) {
        text("This cannot be played here.", flex_1, truncate, mx(1),
             text_size(px(13)), text_color(CIVUE_WHITE));
      }
      else {
        text(line, flex_shrink_0, mx(1), font_mono, text_size(px(12)),
             line_height(px(16)), text_color(CIVUE_WHITE));
        seek_bar(app, id_in(id, "seek"), video, v);
      }

      volume(id_in(id, "volume"), video, v, rgb(0xdbdbde), CIVUE_WHITE);
    }
  }

  return play;
}

void media_audio(App *app, civue_id id, Snowflake message_id,
                 const MediaAudio *a) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  bool voice = a->nwaveform != 0;
  // made once played, as a video is.
  Player *p = player_find(app, id);
  civue_video *video =
    p ? player_of(app, id, message_id, a->url, nullptr)->video : nullptr;
  civue_video_info v = video ? video_frame(ui, video)
                             : (civue_video_info){.volume = 1};
  bool play = false;

  // a player that failed tells nothing more.
  if (v.state == CIVUE_VIDEO_FAILED) {
    v = (civue_video_info){.state = CIVUE_VIDEO_FAILED, .volume = 1};
  }

  // an ogg says how long it is only once read to its end.
  v.duration = v.duration > 0 ? v.duration : a->duration;

  if (v.playing) {
    civue_request_repaint_after(ui, AUDIO_TICK);
  }

  div(key(id), relative, w(full), max_w(px(voice ? VOICE_WIDTH : AUDIO_WIDTH))) {
    if (a->spoiler && !app_revealed(app, id)) {
      div(flex, items_center, justify_center, w(full),
          h(px(voice ? 56 : 102)), rounded(px(voice ? 28 : 8)),
          bg(k->surface), border(1), border_color(k->border),
          cursor_pointer) {
        if (button().activated) {
          app_reveal(app, id);
        }

        div(px(3), py(px(6)), rounded(full), bg(rgba(0x00000099)),
            hover(bg(rgba(0x000000e0)))) {
          text("SPOILER", text_size(px(15)), line_height(px(18)),
               font_weight(semibold), text_color(CIVUE_WHITE));
        }
      }

      continue;
    }

    play = voice ? voice_message(app, id, video, &v, a)
                 : audio_card(app, id, video, &v, a);
  }

  if (play && video) {
    toggle_play(video, &v);
  }
  else if (play && a->url) {
    player_of(app, id, message_id, a->url,
              &(civue_video_options){.autoplay = true});
  }
}

/* ========================================================================== */
/* pictures copied and saved, fetched again from the cdn as they were sent.   */
/* ========================================================================== */

constexpr size_t SAVE_MOST = 512u << 20;

void image_ref_set(ImageRef *ref, const MediaItem *item) {
  str_set(&ref->url, item->url);
  str_set(&ref->proxy_url, item->proxy_url);
  str_set(&ref->filename, item->filename);
  ref->video = item->kind != MEDIA_IMAGE;
}

void image_ref_drop(ImageRef *ref) {
  free(ref->url);
  free(ref->proxy_url);
  free(ref->filename);
  *ref = (ImageRef){};
}

// where the picture is fetched from: the proxy's copy of what an embed links
// to, the cdn's of an attachment.
static const char *source_of(const ImageRef *ref) {
  return ref->filename || !ref->proxy_url ? ref->url : ref->proxy_url;
}

// the file is written to `path`, or put on the clipboard when it is null.
static void fetched(void *ctx, const HttpResponse *res) {
  char *path = ctx;

  if (res->status == 200 && res->body_len) {
    if (!path) {
      civue_clipboard_set_image((const uint8_t *)res->body, res->body_len);
    }
    else {
      FILE *file = fopen(path, "wb");

      if (file) {
        fwrite(res->body, 1, res->body_len, file);
        fclose(file);
      }
    }
  }

  free(path);
}

static void fetch_to(const ImageRef *ref, char *path) {
  const char *url = source_of(ref);

  if (!url) {
    free(path);
    return;
  }

  http_send(&(HttpRequest){.url = url, .max_response_len = SAVE_MOST},
            fetched, path);
}

void media_copy_image(const ImageRef *ref) {
  fetch_to(ref, nullptr);
}

// its attachment's name, else the last part of its url.
static void name_of(const ImageRef *ref, char *out, size_t cap) {
  const char *url = ref->url ? ref->url : "";
  const char *end = url + strcspn(url, "?#");
  const char *start = end;

  while (start > url && start[-1] != '/') {
    start--;
  }

  if (ref->filename && *ref->filename) {
    snprintf(out, cap, "%s", ref->filename);
  }
  else if (end > start) {
    snprintf(out, cap, "%.*s", (int)(end - start), start);
  }
  else {
    snprintf(out, cap, "image");
  }
}

static void save_picked(char *path, void *ctx) {
  char *url = ctx;

  if (path) {
    http_send(&(HttpRequest){.url = url, .max_response_len = SAVE_MOST},
              fetched, path);
  }

  free(url);
}

void media_save_image(const ImageRef *ref) {
  const char *url = source_of(ref);
  char name[256];

  if (!url) {
    return;
  }

  name_of(ref, name, sizeof name);
  save_file_later(name, save_picked, strdup(url));
}

/* ========================================================================== */
/* the viewer's state.                                                        */
/* ========================================================================== */

static void viewer_close(App *app) {
  struct Media *m = media_of(app);

  for (size_t i = 0; i < m->count; i++) {
    player_drop(app, id_at(id("viewer-video"), i));

    for (size_t j = 0; j < countof(m->held[i].strings); j++) {
      free(m->held[i].strings[j]);
    }
  }

  free(m->held);
  m->held = nullptr;
  m->count = m->index = 0;
  m->zoomed = false;
  m->menu_open = false;
}

// the message the media come from: one of the channel shown, or one a
// message of it forwards.
static const Message *message_of(App *app, Snowflake id) {
  Channel *c = app_channel(app);
  const Message *found = c ? store_message(c, id) : nullptr;

  for (size_t i = 0; c && !found && i < c->nmessages; i++) {
    const Message *ref = c->messages[i]->referenced;

    found = ref && ref->id == id ? ref : nullptr;
  }

  return found;
}

static void viewer_open(App *app, Snowflake message_id, const MediaItem *items,
                        size_t count, size_t index) {
  struct Media *m = media_of(app);
  const Message *msg = message_of(app, message_id);
  Channel *c = app_channel(app);

  viewer_close(app);
  m->held = calloc(count, sizeof *m->held);

  for (size_t i = 0; i < count; i++) {
    Held *h = &m->held[i];

    h->item = items[i];
    h->strings[0] = str_dup(items[i].url);
    h->strings[1] = str_dup(items[i].proxy_url);
    h->strings[2] = str_dup(items[i].poster);
    h->strings[3] = str_dup(items[i].filename);
    h->item.url = h->strings[0];
    h->item.proxy_url = h->strings[1];
    h->item.poster = h->strings[2];
    h->item.filename = h->strings[3];
  }

  m->count = count;
  m->index = index;
  m->message_id = message_id;
  m->author_id = msg ? msg->author_id : 0;
  m->guild_id = c ? c->guild_id : 0;
  m->sent_at = msg ? msg->timestamp : 0;
  m->author[0] = 0;

  if (msg) {
    snprintf(m->author, sizeof m->author, "%s",
             store_author(app->session->store, msg).name);
  }

  m->zoomed = false;
  m->opens++;
  app->popover = POPOVER_NONE;
  // the arrows and space go to the viewer, not to the composer.
  civue_ui_current()->focus = 0;
}

bool media_viewing(App *app) {
  return app->media != nullptr &&
         (app->media->count != 0 || app->media->full_id != 0);
}

/* ========================================================================== */
/* a media of a message.                                                      */
/* ========================================================================== */

static void spoiler_cover(App *app, const MediaItem *item, civue_rect r,
                          float radius) {
  char url[CDN_URL_MAX];

  // the picture under it at its smallest, too blurred to make out.
  picture_url(url, item, 8, 8, false);
  picture(app, url, r, radius, false);

  div(absolute, left(0), top(0), w(full), h(full), flex, items_center,
      justify_center, bg(rgba(0x1e1f22cc))) {
    div(px(3), py(px(6)), rounded(full), bg(rgba(0x00000099)),
        hover(bg(rgba(0x000000e0)))) {
      text("SPOILER", text_size(px(15)), line_height(px(18)),
           font_weight(semibold), text_color(CIVUE_WHITE));
    }
  }
}

// the mark of a gif that does not move, gone under the pointer.
static void gif_badge(civue_rect r) {
  if (over(r)) {
    return;
  }

  div(absolute, left(px(6)), top(px(6)), w(px(29)), h(px(22)), flex,
      items_center, justify_center, rounded(px(3)), bg(rgba(0x202225cc))) {
    text("GIF", text_size(px(11)), line_height(px(14)), font_weight(bold),
         text_color(CIVUE_WHITE));
  }
}

static void play_badge(void) {
  div(absolute, left(0), top(0), w(full), h(full), flex, items_center,
      justify_center) {
    div(flex, items_center, justify_center, size(12), rounded(full),
        bg(rgba(0x00000099)), hover(bg(rgba(0x000000cc))),
        text_color(CIVUE_WHITE)) {
      icon(mingcute, play_fill, size(6));
    }
  }
}

static void video_tile(App *app, civue_id id, Snowflake message_id,
                       const MediaItem *items, size_t count, size_t index,
                       civue_rect r, float radius) {
  civue_ui *ui = civue_ui_current();
  const MediaItem *item = &items[index];
  Player *p = player_find(app, id);
  char poster[CDN_URL_MAX];

  picture_url(poster, item, civue_rect_w(r), civue_rect_h(r), false);

  if (p == nullptr) {
    picture(app, poster, r, radius, false);
    play_badge();

    // among other media, a video opens the viewer as they do.
    if (button().activated) {
      if (count > 1) {
        viewer_open(app, message_id, items, count, index);
      }
      else {
        player_of(app, id, message_id, item->url,
                  &(civue_video_options){.autoplay = true});
      }
    }

    return;
  }

  p = player_of(app, id, message_id, item->url, nullptr);
  civue_video *video = p->video;
  civue_video_info v = video_frame(ui, video);

  video_seen(app, item, &v);

  if (v.texture == 0) {
    picture(app, poster, r, radius, false);
  }

  frame_of(&v, r, radius);

  if (v.state == CIVUE_VIDEO_FAILED) {
    div(absolute, left(0), top(0), w(full), h(full), flex, items_center,
        justify_center, px(4), bg(rgba(0x000000b3))) {
      text("This video cannot be played here.", text_center, text_size(px(14)),
           text_color(CIVUE_WHITE));
    }

    if (button().activated && item->url) {
      civue_open_url(item->url);
    }

    return;
  }

  if (button().activated) {
    toggle_play(video, &v);
  }

  if (controls_shown(id, r, &v, CONTROLS_LINGER) &&
      controls(app, id_in(id, "controls"), video, &v, false, radius)) {
    fullscreen_enter(app, id);
  }
}

static void gifv_tile(App *app, civue_id id, Snowflake message_id,
                      const MediaItem *item, civue_rect r, float radius) {
  civue_ui *ui = civue_ui_current();
  char poster[CDN_URL_MAX];
  bool play = moving();
  Player *p = player_of(
    app, id, message_id, item->proxy_url ? item->proxy_url : item->url,
    &(civue_video_options){.autoplay = play, .loop = true, .muted = true});
  civue_video_info v = p ? video_frame(ui, p->video)
                         : (civue_video_info){.state = CIVUE_VIDEO_FAILED};

  if (p && v.playing != play) {
    if (play) {
      civue_video_play(p->video);
    }
    else {
      civue_video_pause(p->video);
    }
  }

  if (v.texture == 0) {
    picture_url(poster, item, civue_rect_w(r), civue_rect_h(r), false);
    picture(app, poster, r, radius, false);
  }

  frame_of(&v, r, radius);

  if (!play) {
    gif_badge(r);
  }
}

void media_tile(App *app, civue_id id, Snowflake message_id,
                const MediaItem *items, size_t count, size_t index,
                civue_vec2 size, float radius) {
  const Look *k = &app->look;
  const MediaItem *item = &items[index];
  div(key(id), relative, flex_shrink_0, w(px(size.x)), max_w(full),
      h(px(size.y)), rounded(px(radius)), bg(k->surface), overflow_hidden,
      cursor_pointer) {
    civue_rect r = here();
    civue_ui *ui = civue_ui_current();
    bool hidden = item->spoiler && !app_revealed(app, id);

    if (ui->input.pressed[1] && over(r) && !hidden &&
        !civue_under_overlay(ui, ui->input.mouse)) {
      image_ref_set(&app->context_image, item);
    }

    if (hidden) {
      spoiler_cover(app, item, r, radius);

      if (button().activated) {
        app_reveal(app, id);
      }

      continue;
    }

    switch (item->kind) {
      case MEDIA_VIDEO:
        video_tile(app, id, message_id, items, count, index, r, radius);
        break;
      case MEDIA_GIFV:
        gifv_tile(app, id, message_id, item, r, radius);

        if (button().activated) {
          viewer_open(app, message_id, items, count, index);
        }

        break;
      case MEDIA_IMAGE: {
        bool play = item->animated && moving();
        char url[CDN_URL_MAX];

        picture_url(url, item, civue_rect_w(r), civue_rect_h(r), play);
        item_picture(app, item, url, r, radius, play, 0);

        if (item->animated && !play) {
          gif_badge(r);
        }

        if (button().activated) {
          viewer_open(app, message_id, items, count, index);
        }

        break;
      }
    }
  }
}

civue_vec2 media_fit(uint32_t width, uint32_t height, float max_width,
                     float max_height) {
  double w = width ? width : max_width;
  double h = height ? height : max_height;
  double scale = fmin(1, fmin(max_width / w, max_height / h));

  return point(fmax(round(w * scale), 16), fmax(round(h * scale), 16));
}

constexpr float MOSAIC_WIDTH = 550;
constexpr float MOSAIC_MAX_HEIGHT = 350;
constexpr float MOSAIC_RADIUS = 8;

// a row of a mosaic: tiles of `size` side by side.
static void mosaic_row(App *app, Snowflake message_id, const MediaItem *items,
                       const civue_id *ids, size_t n, size_t from,
                       size_t across, civue_vec2 size) {
  div(flex, gap(1), flex_shrink_0) {
    for (size_t i = from; i < from + across && i < n; i++) {
      media_tile(app, ids[i], message_id, items, n, i, size, 2);
    }
  }
}

void media_mosaic(App *app, civue_id box, Snowflake message_id,
                  const MediaItem *items, const civue_id *ids, size_t n) {
  float room = (float)last_size(box).x;
  float wide = room > 0 ? fminf(room, MOSAIC_WIDTH) : MOSAIC_WIDTH;
  float half = roundf((wide - 4) / 2), third = roundf((wide - 8) / 3);

  div(key(box), flex, flex_col, gap(1), mt(1), w(full), max_w(px(wide)),
      rounded(px(MOSAIC_RADIUS)), overflow_hidden) {
    if (n == 1) {
      civue_vec2 size =
        media_fit(items[0].width, items[0].height, wide, MOSAIC_MAX_HEIGHT);

      media_tile(app, ids[0], message_id, items, 1, 0, size, MOSAIC_RADIUS);
    }
    else if (n == 2) {
      mosaic_row(app, message_id, items, ids, n, 0, 2,
                 point(half, fminf(half, 280)));
    }
    else if (n == 3) {
      float left = roundf(2 * (wide - 4) / 3);

      div(flex, gap(1)) {
        media_tile(app, ids[0], message_id, items, n, 0, point(left, 350), 2);

        div(flex, flex_col, gap(1)) {
          for (size_t i = 1; i < 3; i++) {
            media_tile(app, ids[i], message_id, items, n, i,
                       point(wide - 4 - left, 173), 2);
          }
        }
      }
    }
    else if (n == 4) {
      mosaic_row(app, message_id, items, ids, n, 0, 2, point(half, 173));
      mosaic_row(app, message_id, items, ids, n, 2, 2, point(half, 173));
    }
    else {
      size_t lead = n % 3;

      if (lead == 1) {
        mosaic_row(app, message_id, items, ids, n, 0, 1, point(wide, 280));
      }
      else if (lead == 2) {
        mosaic_row(app, message_id, items, ids, n, 0, 2,
                   point(half, fminf(half, 280)));
      }

      for (size_t i = lead; i < n; i += 3) {
        mosaic_row(app, message_id, items, ids, n, i, 3, point(third, third));
      }
    }
  }
}

/* ========================================================================== */
/* the viewer over the window: the media as large as it fits, who sent it     */
/* and what can be done with it above, the way to the other media of the      */
/* message on its sides and under it.                                         */
/* ========================================================================== */

// the margins of its grid, and the height of its rows of buttons.
constexpr float VIEWER_MARGIN_Y = 36;
constexpr float VIEWER_MARGIN_X = 24;
constexpr float VIEWER_BAR = 40;
constexpr float THUMB = 40;

static bool viewer_action(App *app, civue_id id, civue_icon glyph_icon,
                          const char *label) {
  const Look *k = &app->look;
  bool pressed = false;

  div(key(id), flex, items_center, justify_center, flex_shrink_0, size(8),
      rounded(md), text_color(k->text),
      hover(bg(k->hover), text_color(k->strong)), cursor_pointer) {
    civue_button_state state = button();

    pressed = state.activated;
    civue_node_icon(civue_ui_current(), glyph_icon,
                    &CIVUE_NODE_STYLE(.w = civue_px(20), .h = civue_px(20)));
    hint(app, id, &state.response, label, CIVUE_TOOLTIP_BELOW);
  }

  return pressed;
}

// a round button 40 points across.
static bool viewer_button(App *app, civue_id id, civue_icon glyph_icon,
                          const char *label) {
  const Look *k = &app->look;
  bool pressed = false;

  div(key(id), flex, items_center, justify_center, flex_shrink_0, size(10),
      rounded(full), bg(k->frame), border(1), border_color(k->border_strong),
      text_color(k->text), hover(bg(k->surface_high), text_color(k->strong)),
      cursor_pointer) {
    civue_button_state state = button();

    pressed = state.activated;
    civue_node_icon(civue_ui_current(), glyph_icon,
                    &CIVUE_NODE_STYLE(.w = civue_px(20), .h = civue_px(20)));
    hint(app, id, &state.response, label, CIVUE_TOOLTIP_BELOW);
  }

  return pressed;
}

typedef struct {
  bool close, zoom;
} BarResult;

// who sent it on the left, what can be done with it and the way out on the
// right.
static BarResult viewer_bar(App *app, const MediaItem *item) {
  civue_ui *ui = civue_ui_current();
  struct Media *m = media_of(app);
  const User *author = store_user(app->session->store, m->author_id);
  BarResult result = {};
  bool open = false, copy = false;
  char when[64] = "";

  if (m->sent_at) {
    format_stamp(m->sent_at, when, sizeof when);
  }

  div(absolute, left(px(VIEWER_MARGIN_X)), top(px(VIEWER_MARGIN_Y)),
      w(px(ui->size.x - 2 * VIEWER_MARGIN_X)), h(px(VIEWER_BAR)), flex,
      items_center, gap(3)) {
    div(flex, items_center, gap(3), flex_1, min_w(0)) {
      if (author) {
        avatar(app, author, m->guild_id, 40, false, CIVUE_BLACK);
      }

      div(flex, flex_col, min_w(0)) {
        text(*m->author       ? m->author
             : item->filename ? item->filename
                              : "",
             truncate, text_size(px(16)), line_height(px(20)),
             font_weight(semibold), text_color(CIVUE_WHITE));

        if (*when) {
          text(when, truncate, text_size(px(12)), line_height(px(16)),
               text_color(rgb(0xb5b6bc)));
        }
      }
    }

    div(flex, items_center, gap(1), flex_shrink_0, p(px(3)), rounded(lg),
        bg(app->look.frame), border(1), border_color(app->look.border_strong)) {
      if (item->kind == MEDIA_IMAGE) {
        result.zoom = viewer_action(app, id("viewer-zoom"),
                                    m->zoomed ? CIVUE_ICON(mingcute, zoom_out_fill)
                                              : CIVUE_ICON(mingcute, zoom_in_fill),
                                    m->zoomed ? "Zoom Out" : "Zoom In");
      }

      copy = viewer_action(app, id("viewer-copy"), CIVUE_ICON(mingcute, link_fill),
                           "Copy Link");
      open =
        viewer_action(app, id("viewer-open"), CIVUE_ICON(mingcute, external_link_fill),
                      "Open in Browser");
    }

    result.close =
      viewer_button(app, id("viewer-close"), CIVUE_ICON(mingcute, close_fill), "Close");
  }

  if (open && item->url) {
    civue_open_url(item->url);
  }

  if (copy && item->url) {
    civue_clipboard_set_text(item->url, strlen(item->url));
  }

  return result;
}

// where discord puts the media: the larger of what fits under the bars and
// what fits between the arrows, never larger than it is.
static civue_rect viewer_room(const MediaItem *item, bool several) {
  civue_ui *ui = civue_ui_current();
  float width = ui->size.x, height = ui->size.y;
  civue_vec2 a =
    fit(item->width, item->height,
        point(width - 2 * (several ? 76 : 24), height - 176), false);
  civue_vec2 b =
    fit(item->width, item->height,
        point(width - 544, height - 2 * (several ? 88 : 36)), false);
  civue_vec2 size = a.x >= b.x ? a : b;

  return xywh((width - size.x) / 2, (height - size.y) / 2, size.x, size.y);
}

// keeps a zoomed image over the window: centered when it fits, never
// leaving an edge empty when it does not.
static civue_vec2 clamp_pan(civue_vec2 at, civue_vec2 size) {
  civue_ui *ui = civue_ui_current();

  return point(size.x <= ui->size.x ? (ui->size.x - size.x) / 2
                                    : fmin(fmax(at.x, ui->size.x - size.x), 0),
               size.y <= ui->size.y ? (ui->size.y - size.y) / 2
                                    : fmin(fmax(at.y, ui->size.y - size.y), 0));
}

// zooms in on `at`, the point under `focus` staying under it.
static void zoom_in(struct Media *m, civue_rect at, civue_vec2 focus) {
  civue_vec2 size = point(civue_rect_w(at) * ZOOM, civue_rect_h(at) * ZOOM);

  m->zoomed = true;
  m->pan = clamp_pan(point(focus.x - (focus.x - at.x0) * ZOOM,
                           focus.y - (focus.y - at.y0) * ZOOM),
                     size);
}

// an image zoomed in, dragged or scrolled around, and zoomed out by a press
// that barely moved. one not zoomed in zooms in where it is pressed.
static void viewer_image(App *app, const MediaItem *item, civue_id id,
                         civue_rect r, const char *url, bool play) {
  civue_ui *ui = civue_ui_current();
  struct Media *m = media_of(app);
  civue_response press = civue_interact(ui, id, r, CIVUE_SENSE_DRAG);
  civue_vec2 size = point(civue_rect_w(r), civue_rect_h(r));
  // zoomed in, it is the proxy's file as it was sent. one discord gave no
  // size for is read whole, for the size it is.
  const char *full =
    item->proxy_url && !item->unsized ? item->proxy_url : item->url;
  bool shown = m->zoomed && full && picture(app, full, r, 0, play);

  if (!shown && item->unsized) {
    shown = item_picture(app, item, item->url, r, 0, play, 4096);
  }

  // what the chat showed stands in while the larger one loads.
  if (!shown && !item_picture(app, item, url, r, 0, play, 0)) {
    char small[CDN_URL_MAX];

    picture_url(small, item, fminf(size.x, 550), fminf(size.y, 350), false);
    picture(app, small, r, 0, false);
  }

  if (!m->zoomed) {
    if (press.clicked && ui->input.has_mouse) {
      zoom_in(m, r, ui->input.mouse);
    }

    return;
  }

  if (press.dragging && ui->input.has_mouse) {
    m->pan = clamp_pan(point(m->pan.x + ui->input.mouse.x - ui->last_mouse.x,
                             m->pan.y + ui->input.mouse.y - ui->last_mouse.y),
                       size);
  }

  if (press.hovered && (ui->input.scroll.x != 0 || ui->input.scroll.y != 0)) {
    m->pan = clamp_pan(
      point(m->pan.x + ui->input.scroll.x, m->pan.y + ui->input.scroll.y),
      size);
  }

  if (press.released && ui->input.has_mouse &&
      hypot(ui->input.mouse.x - ui->press_origin.x,
            ui->input.mouse.y - ui->press_origin.y) < ZOOM_CLICK) {
    m->zoomed = false;
  }
}

// a video or a gif, playing at once.
static void viewer_video(App *app, const MediaItem *item, civue_id id,
                         civue_rect r, const char *poster, bool *close) {
  civue_ui *ui = civue_ui_current();
  struct Media *m = media_of(app);
  bool gifv = item->kind == MEDIA_GIFV;
  const char *source = gifv && item->proxy_url ? item->proxy_url : item->url;
  Player *p = player_of(app, id, m->message_id, source,
                        &(civue_video_options){
                          .autoplay = true,
                          .loop = gifv,
                          .muted = gifv,
                        });

  if (p == nullptr) {
    picture(app, poster, r, 0, false);
    return;
  }

  civue_video *video = p->video;
  civue_video_info v = video_frame(ui, video);

  video_seen(app, item, &v);

  if (v.texture == 0) {
    picture(app, poster, r, 0, false);
  }

  frame_of(&v, r, 0);

  // a gif is no more than a picture: a press on it is one outside.
  if (gifv) {
    *close |= button().activated;
    return;
  }

  if (button().activated || civue_key_pressed(ui, CIVUE_KEY_SPACE)) {
    toggle_play(video, &v);
  }

  if (controls_shown(id, r, &v, CONTROLS_LINGER_VIEWER) &&
      controls(app, id_in(id, "controls"), video, &v, false, 0)) {
    fullscreen_enter(app, id);
  }
}

// the media at `at`, coming in from 90% of its size as `grow` goes to 1.
static void viewer_media(App *app, const MediaItem *item, civue_rect at,
                         float grow, bool *close) {
  struct Media *m = media_of(app);
  civue_id id = id_at(id("viewer-video"), m->index);
  bool image = item->kind == MEDIA_IMAGE;
  bool play = item->animated && moving();
  char url[CDN_URL_MAX];

  if (m->zoomed && image) {
    at = xywh(m->pan.x, m->pan.y, civue_rect_w(at) * ZOOM,
              civue_rect_h(at) * ZOOM);
  }
  else {
    float scale = .9f + .1f * grow;
    double cx = (at.x0 + at.x1) / 2, cy = (at.y0 + at.y1) / 2;
    double hw = civue_rect_w(at) * scale / 2, hh = civue_rect_h(at) * scale / 2;

    at = civue_rect_from(cx - hw, cy - hh, cx + hw, cy + hh);
  }

  picture_url(url, item, civue_rect_w(at), civue_rect_h(at), play);

  div(key(id_in(id, "media")), absolute, left(px(at.x0)), top(px(at.y0)),
      w(px(civue_rect_w(at))), h(px(civue_rect_h(at))),
      style(.cursor = !image      ? CIVUE_CURSOR_DEFAULT
                      : m->zoomed ? CIVUE_CURSOR_GRABBING
                                  : CIVUE_CURSOR_ZOOM_IN,
            .has_cursor = true)) {
    civue_ui *ui = civue_ui_current();

    if (ui->input.pressed[1] && over(here())) {
      m->menu_open = true;
      m->menu_at = ui->input.mouse;
    }

    if (image) {
      viewer_image(app, item, id_in(id, "press"), here(), url, play);
    }
    else {
      viewer_video(app, item, id, here(), url, close);
    }
  }
}

constexpr float VIEWER_MENU_WIDTH = 220;

// what a right click on the media offers, over a catch of the window's
// presses that closes it.
static void viewer_menu(App *app, const MediaItem *item) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  struct Media *m = media_of(app);
  bool picture = item->kind == MEDIA_IMAGE;
  float height = 10 + (picture ? 4 : 3) * 40;
  civue_rect room = overlay_room();
  float left = fminf(m->menu_at.x, (float)room.x1 - VIEWER_MENU_WIDTH);
  float top = fminf(m->menu_at.y, (float)room.y1 - height);
  civue_id base = id("viewer-menu");
  bool copy = false, save = false, link = false, open = false;

  div(key(id_in(base, "catch")), absolute, left(0), top(0), w(px(ui->size.x)),
      h(px(ui->size.y))) {
    civue_response r =
      civue_interact(ui, id_in(base, "catch"), here(), CIVUE_SENSE_CLICK);

    if (r.pressed) {
      m->menu_open = false;
    }
  }

  div(key(base), absolute, flex, flex_col, left(px(left)), top(px(top)),
      w(px(VIEWER_MENU_WIDTH)), p(1), rounded(xl), bg(k->popover), border(1),
      border_color(k->border_strong), shadow(lg)) {
    if (picture) {
      copy = menu_row(app, id_at(base, 1), CIVUE_ICON(mingcute, pic_fill),
                      "Copy Image", k->text);
    }

    save = menu_row(app, id_at(base, 2), CIVUE_ICON(mingcute, download_2_fill),
                    picture ? "Save Image" : "Save Video", k->text);
    link = menu_row(app, id_at(base, 3), CIVUE_ICON(mingcute, link_fill),
                    "Copy Link", k->text);
    open = menu_row(app, id_at(base, 4),
                    CIVUE_ICON(mingcute, external_link_fill), "Open Link",
                    k->text);
  }

  if (!copy && !save && !link && !open) {
    return;
  }

  ImageRef ref = {};

  image_ref_set(&ref, item);
  m->menu_open = false;

  if (copy) {
    media_copy_image(&ref);
  }
  else if (save) {
    media_save_image(&ref);
  }
  else if (link && item->url) {
    civue_clipboard_set_text(item->url, strlen(item->url));
  }
  else if (open && item->url) {
    civue_open_url(item->url);
  }

  image_ref_drop(&ref);
}

static void viewer_thumbs(App *app, size_t *to) {
  civue_ui *ui = civue_ui_current();
  struct Media *m = media_of(app);
  float wide = (float)m->count * (THUMB + 2) - 2;

  div(absolute, left(px((ui->size.x - wide) / 2)),
      top(px(ui->size.y - VIEWER_MARGIN_Y - THUMB)), flex, gap(px(2)),
      rounded(lg), overflow_hidden) {
    for (size_t i = 0; i < m->count; i++) {
      const MediaItem *item = &m->held[i].item;
      char url[CDN_URL_MAX];

      div(key(id_at(id("viewer-thumb"), i)), relative, size(px(THUMB)),
          flex_shrink_0, bg(app->look.frame), cursor_pointer) {
        if (button().activated) {
          *to = i;
        }

        picture_url(url, item, THUMB, THUMB, false);
        picture(app, url, here(), 0, false);

        if (i != m->index) {
          fill(here(), rgba(0x00000080), 0);
        }
      }
    }
  }
}

// the player over the whole screen, black around it, its controls along the
// bottom while the pointer moves.
static void fullscreen(App *app) {
  civue_ui *ui = civue_ui_current();
  struct Media *m = media_of(app);
  Player *p = player_find(app, m->full_id);

  m->seen_full |= m->made_full && ui->window_fullscreen;

  // its player went, or the user gave the screen back through the system.
  if (p == nullptr || (m->seen_full && !ui->window_fullscreen)) {
    fullscreen_leave(app);
    return;
  }

  p->used_at = ui->now;

  civue_video *video = p->video;
  civue_video_info v = video_frame(ui, video);
  civue_vec2 size =
    fit(v.width, v.height, point(ui->size.x, ui->size.y), true);
  civue_rect at = xywh((ui->size.x - size.x) / 2, (ui->size.y - size.y) / 2,
                       size.x, size.y);
  bool leave = false;

  app->covers_buttons = true;

  overlay() {
    div(key(id("fullscreen")), left(0), top(0), w(px(ui->size.x)),
        h(px(ui->size.y)), bg(CIVUE_BLACK)) {
      civue_rect all = here();

      if (v.texture != 0) {
        frame_of(&v, at, 0);
      }

      if (button().activated || civue_key_pressed(ui, CIVUE_KEY_SPACE)) {
        toggle_play(video, &v);
      }

      if (controls_shown(m->full_id, all, &v, CONTROLS_LINGER_VIEWER)) {
        leave = controls(app, id_in(id("fullscreen"), "controls"), video, &v,
                         true, 0);
      }
    }
  }

  if (leave || civue_key_pressed(ui, CIVUE_KEY_ESCAPE)) {
    fullscreen_leave(app);
  }
}

void media_viewer(App *app) {
  civue_ui *ui = civue_ui_current();
  struct Media *m = media_of(app);

  if (m->full_id != 0) {
    fullscreen(app);
    return;
  }

  if (m->count == 0) {
    return;
  }

  MediaItem *item = &m->held[m->index].item;

  if (item->unsized) {
    MediaSeen seen = media_seen(app, item->url);

    item->width = seen.width ? seen.width : item->width;
    item->height = seen.width ? seen.height : item->height;
  }

  civue_id opening = id_at(id("viewer-opening"), m->opens);
  float shade = civue_animate_from(ui, id_in(opening, "shade"), 0, 1, .2f);
  float grow =
    civue_ease(civue_animate_from(ui, id_in(opening, "grow"), 0, 1, .2f));
  bool several = m->count > 1;
  civue_rect at = viewer_room(item, several);
  bool close = false, back = false, next = false, zoom = false;
  size_t to = m->index;

  app->covers_buttons = true;

  overlay() {
    div(key(id("viewer-backdrop")), left(0), top(0), w(px(ui->size.x)),
        h(px(ui->size.y)), bg(civue_alpha(rgba(0x000000eb), shade))) {
      close = button().activated;

      viewer_media(app, item, at, grow, &close);

      // what is around the media gives it the room while it is zoomed in.
      if (!m->zoomed) {
        BarResult bar = viewer_bar(app, item);

        close |= bar.close;
        zoom = bar.zoom;

        if (several) {
          float mid = ui->size.y / 2 - VIEWER_BAR / 2;

          div(absolute, left(px(VIEWER_MARGIN_X)), top(px(mid))) {
            back = viewer_button(app, id("viewer-back"),
                                 CIVUE_ICON(mingcute, left_fill), "Previous");
          }

          div(absolute, left(px(ui->size.x - VIEWER_MARGIN_X - VIEWER_BAR)),
              top(px(mid))) {
            next = viewer_button(app, id("viewer-next"),
                                 CIVUE_ICON(mingcute, right_fill), "Next");
          }

          viewer_thumbs(app, &to);
        }
      }

      if (m->menu_open) {
        viewer_menu(app, item);
      }
    }
  }

  // escape closes the menu before the viewer.
  if (m->menu_open && civue_key_pressed(ui, CIVUE_KEY_ESCAPE)) {
    m->menu_open = false;
  }
  else {
    close |= civue_key_pressed(ui, CIVUE_KEY_ESCAPE);
  }

  // space plays a video, and goes on through the rest.
  if (several) {
    back |= civue_key_pressed(ui, CIVUE_KEY_LEFT) ||
            civue_key_pressed(ui, CIVUE_KEY_UP);
    next |=
      civue_key_pressed(ui, CIVUE_KEY_RIGHT) ||
      civue_key_pressed(ui, CIVUE_KEY_DOWN) ||
      (item->kind != MEDIA_VIDEO && civue_key_pressed(ui, CIVUE_KEY_SPACE));
  }

  if (zoom && m->zoomed) {
    m->zoomed = false;
  }
  else if (zoom) {
    zoom_in(m, at, point((at.x0 + at.x1) / 2, (at.y0 + at.y1) / 2));
  }

  if (back || next || to != m->index) {
    player_drop(app, id_at(id("viewer-video"), m->index));
    m->index = to != m->index ? to
               : back         ? (m->index + m->count - 1) % m->count
                              : (m->index + 1) % m->count;
    m->zoomed = false;
  }

  if (close) {
    viewer_close(app);
  }
}

void media_free(App *app) {
  if (app->media == nullptr) {
    return;
  }

  viewer_close(app);

  for (uint32_t i = 0; i < app->media->players.len; i++) {
    civue_video_free(app->media->players.v[i].video);
  }

  free(app->media->players.v);
  free(app->media);
  app->media = nullptr;
}
