#include "components.h"

#include <math.h>
#include <stdcountof.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <civue/dsl.h>

#include "discord/live.h"
#include "forms.h"
#include "voice/camera.h"
#include "voice/devices.h"
#include "voice/screen.h"
#include "voice/voice.h"
#include "widgets.h"

constexpr float TILE_GAP = 8;
constexpr float TILE_RADIUS = 8;
constexpr size_t TILES_MAX = 50;
// how tall the others are under the tile that is shown large.
constexpr float STRIP = 112;
// the avatar of who is in a call, and the one they get when the row of
// them is wider than the call.
constexpr float FACE = 80;
constexpr float FACE_SMALL = 40;
constexpr float FACE_GAP = 16;
// the room the header leaves over the tiles, and the tray under them.
constexpr float TILES_TOP = 56;
constexpr float TILES_FOOT = 74;
constexpr float TILES_SIDE = 16;
// what is around the tiles goes once the pointer rested this long, as the
// client's.
constexpr double IDLE_SECONDS = 2;
constexpr float IDLE_FADE = .2f;
// the shades behind the header and the tray, and how far the tray is from
// the call's edges.
constexpr float SHADE = 160;
constexpr float TRAY_EDGE = 16;
// a call that rings beats twice then rests, every so many seconds.
constexpr double RING_SECONDS = 2.5;
constexpr float MENU_WIDTH = 288;
constexpr float BOARD_WIDTH = 420;
constexpr float BOARD_TALL = 420;
constexpr float SIDE_WIDTH = 280;
constexpr float SIDE_ROW = 40;
constexpr int METER_BARS = 28;
// the dialog that asks what to share: how wide, how tall its list is at
// most, and how many of them a row holds.
constexpr float CHOOSE_WIDTH = 720;
constexpr float CHOOSE_TALL = 352;
constexpr int CHOOSE_COLUMNS = 3;

/* ========================================================================== */
/* who is in the call: each with what their camera films, and beside them     */
/* the screens that are shared. learned from the client's stylesheets and     */
/* scripts, whose measures these are.                                         */
/* ========================================================================== */

typedef struct {
  const VoiceState *v;
  // rung to join rather than in the call, and the screen they share rather
  // than them.
  bool rung, screen;
} Tile;

// what a call is drawn with this frame.
typedef struct {
  CallLayout layout;
  // the account is in it.
  bool here_now;
  // how much of what goes while the pointer rests shows, 0 to 1.
  float shown;
} Stage;

static bool speaks(const Session *s, const Channel *c, Snowflake user_id) {
  return s->voice && s->voice_channel_id == c->id &&
         voice_speaking(s->voice, user_id);
}

static bool has_pictures(App *app, const Channel *c) {
  const Session *s = app->session;
  const Store *store = s->store;

  if (s->voice_channel_id == c->id && (s->voice_video || session_sharing(s))) {
    return true;
  }

  for (size_t i = 0; i < store->nvoice_states; i++) {
    const VoiceState *v = &store->voice_states[i];

    if (v->channel_id == c->id && (v->video || v->streaming)) {
      return true;
    }
  }

  return false;
}

CallLayout call_layout(App *app, const Channel *c) {
  if (!channel_is_private(c)) {
    return CALL_NO_CHAT;
  }

  if (!has_pictures(app, c)) {
    return CALL_MINIMUM;
  }

  return app->call_no_chat ? CALL_NO_CHAT : CALL_NORMAL;
}

// everyone in the call, then who a private channel's call still rings.
// `rung` holds the states made up for these.
static size_t people(App *app, const Channel *c, Tile *shown, VoiceState *rung,
                     size_t count) {
  const Store *store = app->session->store;
  const PrivateCall *call = store_call(store, c->id);

  for (size_t i = 0; i < store->nvoice_states && count < TILES_MAX; i++) {
    if (store->voice_states[i].channel_id == c->id) {
      shown[count++] = (Tile){.v = &store->voice_states[i]};
    }
  }

  for (size_t i = 0; call && i < call->nringing && count < TILES_MAX; i++) {
    const VoiceState *in = store_voice_state(store, call->ringing[i]);

    if (!in || in->channel_id != c->id) {
      rung[count] = (VoiceState){.user_id = call->ringing[i]};
      shown[count] = (Tile){.v = &rung[count], .rung = true};
      count++;
    }
  }

  return count;
}

// the ring around who a call rings, `width` points thick outside `r`: it
// comes and grows away twice, then rests, as the client's keyframes have it.
static void ring_pulse(const Look *k, civue_rect r, float radius, float width,
                       float grow) {
  civue_ui *ui = civue_ui_current();

  if (ui->reduce_motion) {
    return;
  }

  double t = fmod(ui->now, RING_SECONDS) / RING_SECONDS;
  float opacity = 0, scale = 1;

  if (t < .1156) {
    opacity = (float)(t / .1156);
  }
  else if (t < .3902) {
    float beat = (float)((t - .1156) / (.3902 - .1156));

    opacity = 1 - beat;
    scale = 1 + grow * beat;
  }
  else if (t < .6648) {
    float beat = (float)((t - .3904) / (.6648 - .3904));

    opacity = 1 - beat;
    scale = 1 + grow * beat;
  }

  if (opacity > 0) {
    double wide = (civue_rect_w(r) + 2 * width) * scale;
    double tall = (civue_rect_h(r) + 2 * width) * scale;
    double x = (r.x0 + r.x1) / 2, y = (r.y0 + r.y1) / 2;

    stroke(xywh(x - wide / 2, y - tall / 2, wide, tall),
           civue_alpha(k->strong, opacity), width, (radius + width) * scale);
  }

  civue_request_repaint_after(ui, 1.0 / 60);
}

// a right click in `r` asks how loud someone else is heard, where it was.
static void volume_asked(App *app, const Tile *t, civue_rect r) {
  civue_ui *ui = civue_ui_current();
  const Session *s = app->session;
  civue_vec2 at = ui->input.mouse;

  if (t->rung || t->v->user_id == s->store->self_id || !ui->input.has_mouse ||
      !ui->input.pressed[1] || !civue_rect_contains(r, at) ||
      civue_under_overlay(ui, at)) {
    return;
  }

  app->popover = POPOVER_VOICE_VOLUME;
  app->volume_user = t->v->user_id;
  app->volume_screen = t->screen;
  app->volume_anchor = civue_rect_from(at.x, at.y, at.x, at.y);
}

// someone of a call nobody films in: their avatar, ringed while they speak,
// with what they turned off at its corner.
static void face(App *app, const Channel *c, const Tile *t, float size,
                 civue_color ground) {
  const Look *k = &app->look;
  const Session *s = app->session;
  const VoiceState *v = t->v;
  bool small = size < FACE;
  bool speaking = !t->rung && speaks(s, c, v->user_id);
  // the client's: 16 points of icon in 4 of margin, and none of it small.
  float badge = small ? 16 : 24, glyph_size = small ? 10 : 16;

  div(key(id_at(id("face"), v->user_id)), relative, flex_shrink_0,
      size(px(size)), mx(px(FACE_GAP / 2)), cursor_pointer) {
    civue_rect r = here();

    volume_asked(app, t, r);
    profile_trigger(app, v->user_id, c->guild_id, PROFILE_RIGHT);

    faded(t->rung ? .3f : 1) {
      avatar(app, store_user(s->store, v->user_id), c->guild_id, size, false,
             ground);
    }

    if (t->rung) {
      ring_pulse(k, r, size / 2, small ? 1 : 3, .1f);
    }
    else if (speaking) {
      stroke(r, k->positive, 2, size / 2);
      stroke(xywh(r.x0 + 2, r.y0 + 2, size - 4, size - 4), ground, 1,
             size / 2 - 2);
    }

    if (!t->rung && (v->muted || v->deafened)) {
      div(absolute, right(px(-3)), bottom(px(-3)), flex, items_center,
          justify_center, size(px(badge + 6)), rounded(full), bg(k->danger),
          border(3), border_color(ground)) {
        glyph(v->deafened ? CIVUE_ICON(mingcute, headphone_off_fill)
                          : CIVUE_ICON(mingcute, mic_off_fill),
              glyph_size, k->on_danger);
      }
    }
  }
}

// a call nobody films in: everyone in a row, in the middle of it.
static void faces(App *app, const Channel *c, civue_rect room,
                  civue_color ground) {
  Tile shown[TILES_MAX];
  VoiceState rung[TILES_MAX];
  size_t count = people(app, c, shown, rung, 0);
  float size = (FACE + FACE_GAP) * (float)count > civue_rect_w(room)
                 ? FACE_SMALL
                 : FACE;

  div(key(id("stage-faces")), absolute, left(0), top(0), size(full), flex,
      items_center, justify_center, pb(6), overflow_hidden) {
    for (size_t i = 0; i < count; i++) {
      face(app, c, &shown[i], size, ground);
    }
  }
}

// a picture over `r`: all of it with black around it, or cut to its shape.
static void show(civue_texture picture, uint32_t width, uint32_t height,
                 civue_rect r, bool whole) {
  civue_ui *ui = civue_ui_current();
  double room_wide = civue_rect_w(r), room_tall = civue_rect_h(r);
  float uv[4] = {0, 0, 1, 1};

  if (whole) {
    double scale = fmin(room_wide / width, room_tall / height);
    double wide = floor(width * scale), tall = floor(height * scale);

    r = xywh(r.x0 + floor((room_wide - wide) / 2),
             r.y0 + floor((room_tall - tall) / 2), wide, tall);
    civue_image(ui, picture, r, uv, 1, 0, false);
    return;
  }

  float kept = (float)(room_tall / room_wide) * (float)width / (float)height;
  float cut_x = kept > 1 ? (1 - 1 / kept) / 2 : 0;
  float cut_y = kept < 1 ? (1 - kept) / 2 : 0;

  uv[0] = cut_x;
  uv[1] = cut_y;
  uv[2] = 1 - cut_x;
  uv[3] = 1 - cut_y;
  civue_image(ui, picture, r, uv, 1, 12, false);
}

static void focus(App *app, const Tile *t) {
  bool same = app->stage_focus == t->v->user_id &&
              app->stage_focus_screen == t->screen;

  app->stage_focus = same ? 0 : t->v->user_id;
  app->stage_focus_screen = !same && t->screen;
}

// a shared screen with no picture to show: who shares it, and how to watch
// it or why it is not there yet.
static void screen_waits(App *app, const Channel *c, const Tile *t,
                         const LiveStream *live, float face, bool small) {
  const Look *k = &app->look;
  Session *s = app->session;
  Store *store = s->store;
  Snowflake user_id = t->v->user_id;
  bool here_now = s->voice && s->voice_channel_id == c->id;
  const char *status = nullptr;
  char sharing[160];

  if (user_id == store->self_id) {
    bool sent = live && voice_status(live->voice) == VOICE_CONNECTED;
    const char *what = sent ? screen_name() : "";

    snprintf(sharing, sizeof sharing, "You are sharing %s.",
             *what ? what : "your screen");
    status = sent ? sharing
             : live && voice_status(live->voice) == VOICE_FAILED
               ? voice_error(live->voice)
               : "Starting your share...";
  }
  else if (!here_now) {
    status = "Join the call to watch.";
  }
  else if (live && voice_status(live->voice) == VOICE_FAILED) {
    status = voice_error(live->voice);
  }
  else if (live && live->paused) {
    status = "The stream is paused.";
  }
  else if (live) {
    status = "Connecting to the stream...";
  }

  div(flex, flex_col, items_center, gap(3), px(4), max_w(full)) {
    if (small) {
      glyph(CIVUE_ICON(mingcute, monitor_fill), 24, k->subtle);
    }
    else {
      avatar(app, store_user(store, user_id), c->guild_id, face, false,
             k->surface);

      if (status) {
        text(status, max_w(full), truncate, text_size(px(14)),
             line_height(px(18)), text_color(k->subtle));
      }
      else if (form_button(app, id_at(id("stage-watch"), user_id),
                           "Watch Stream", BUTTON_PRIMARY, false)) {
        session_watch(s, user_id);
        app->stage_focus = user_id;
        app->stage_focus_screen = true;
      }
    }
  }
}

// the way out of a stream, in the corner of its tile.
static void screen_close(App *app, const Tile *t) {
  Session *s = app->session;
  Snowflake user_id = t->v->user_id;
  bool own = user_id == s->store->self_id;
  civue_id at = id_at(id("stage-unwatch"), user_id);

  div(key(at), absolute, right(2), top(2), flex, items_center, justify_center,
      size(7), rounded(lg), bg(rgba(0x000000b3)), hover(bg(rgba(0x000000e6))),
      cursor_pointer) {
    civue_button_state state = button();

    glyph(CIVUE_ICON(mingcute, close_fill), 16, CIVUE_WHITE);
    hint(app, at, &state.response, own ? "Stop Sharing" : "Stop Watching",
         CIVUE_TOOLTIP_BELOW);

    if (state.activated && own) {
      session_share_stop(s);
    }
    else if (state.activated) {
      session_unwatch(s, user_id);
    }
  }
}

// what stands at the foot of a tile: a round ground under an icon.
static void tile_status(civue_icon icon, bool compact) {
  div(flex, items_center, justify_center, flex_shrink_0,
      size(px(compact ? 24 : 32)), rounded(full), bg(rgba(0x0000008f))) {
    glyph(icon, compact ? 16 : 20, CIVUE_WHITE);
  }
}

static void tile(App *app, const Channel *c, const Stage *st, const Tile *t,
                 civue_rect at) {
  const Look *k = &app->look;
  Session *s = app->session;
  Store *store = s->store;
  const VoiceState *v = t->v;
  float height = (float)(at.y1 - at.y0);
  float face = fminf(fmaxf(height * 0.3f, 32), FACE);
  bool compact = height < 160;
  bool self = v->user_id == store->self_id;
  // joined, and the call is made: until then it has no pictures.
  bool linked = st->here_now && s->voice != nullptr;
  bool speaking = !t->screen && !t->rung && speaks(s, c, v->user_id);
  const LiveStream *live =
    t->screen && linked ? session_stream(s, v->user_id) : nullptr;
  civue_texture picture = 0;
  uint32_t wide = 0, tall = 0;

  if (t->screen) {
    picture = live && !self
                ? voice_picture(live->voice, v->user_id, &wide, &tall)
                : 0;
  }
  else if (linked && self) {
    picture = s->voice_video ? camera_picture(&wide, &tall) : 0;
  }
  else if (linked && v->video) {
    picture = voice_picture(s->voice, v->user_id, &wide, &tall);
  }

  div(key(id_at(id(t->screen ? "tile-screen" : "tile"), v->user_id)), absolute,
      left(px(at.x0)), top(px(at.y0)), w(px(at.x1 - at.x0)), h(px(height)),
      cursor_pointer) {
    civue_rect r = here();

    volume_asked(app, t, r);

    // who is rung is dim until they answer.
    faded(t->rung ? .3f : 1) {
      div(key(id("tile-body")), relative, size(full), flex, items_center,
          justify_center, rounded(px(TILE_RADIUS)),
          bg(t->screen ? CIVUE_BLACK : k->surface), overflow_hidden) {
        if (button().activated) {
          focus(app, t);
        }

        if (picture != 0 && wide != 0 && tall != 0) {
          show(picture, wide, tall, r, t->screen);
        }
        else if (t->screen) {
          screen_waits(app, c, t, live, face, compact);
        }
        else {
          avatar(app, store_user(store, v->user_id), c->guild_id, face, false,
                 k->surface);
        }

        div(absolute, left(px(compact ? 4 : 12)), right(px(compact ? 4 : 12)),
            bottom(px(compact ? 4 : 12)), flex, items_end, justify_between,
            gap(1)) {
          // the names go with the rest while the pointer rests.
          faded(st->shown) {
            div(flex, items_center, gap(1), min_w(0),
                px(px(compact ? 8 : 12)), py(px(compact ? 4 : 6)),
                rounded(px(TILE_RADIUS)), bg(rgba(0x0000008f))) {
              if (t->screen) {
                glyph(CIVUE_ICON(mingcute, monitor_fill), 16, CIVUE_WHITE);
              }
              else if (t->rung) {
                glyph(CIVUE_ICON(mingcute, phone_outgoing_fill), 16,
                      CIVUE_WHITE);
              }

              text(store_display_name(store, c->guild_id, v->user_id),
                   min_w(0), truncate, text_size(px(14)), line_height(px(18)),
                   font_weight(medium), text_color(CIVUE_WHITE));
            }
          }

          if (!t->screen && !t->rung && v->deafened) {
            tile_status(CIVUE_ICON(mingcute, headphone_off_fill), compact);
          }
          else if (!t->screen && !t->rung && v->muted) {
            tile_status(CIVUE_ICON(mingcute, mic_off_fill), compact);
          }
        }

        if (live) {
          screen_close(app, t);
        }
      }
    }

    if (t->rung) {
      ring_pulse(k, r, TILE_RADIUS, 3, .025f);
    }
    else if (speaking) {
      stroke(r, k->positive, 2, TILE_RADIUS);
      stroke(xywh(r.x0 + 2, r.y0 + 2, civue_rect_w(r) - 4, civue_rect_h(r) - 4),
             CIVUE_BLACK, 1, TILE_RADIUS - 2);
    }
  }
}

// tiles of 16 by 9 as a grid in `room`, as large as it allows.
static void grid(App *app, const Channel *c, const Stage *st,
                 const Tile *shown, size_t count, civue_rect room) {
  float width = (float)(room.x1 - room.x0), height = (float)(room.y1 - room.y0);

  if (!count || width <= 0 || height <= 0) {
    return;
  }

  // the number of columns that leaves the tiles the largest.
  size_t columns = 1, rows = count;
  float tile_width = 0;

  for (size_t n = 1; n <= count; n++) {
    size_t lines = (count + n - 1) / n;
    float fits =
      fminf((width - TILE_GAP * (float)(n - 1)) / (float)n,
            (height - TILE_GAP * (float)(lines - 1)) / (float)lines * 16 / 9);

    if (fits > tile_width) {
      tile_width = fits;
      columns = n;
      rows = lines;
    }
  }

  tile_width = floorf(tile_width);

  float tile_height = floorf(tile_width * 9 / 16);
  float top =
    (height - (float)rows * tile_height - TILE_GAP * (float)(rows - 1)) / 2;

  for (size_t i = 0; i < count; i++) {
    size_t row = i / columns;
    // the last row is centered when it is not full.
    size_t held = row == rows - 1 ? count - row * columns : columns;
    float left =
      (width - (float)held * tile_width - TILE_GAP * (float)(held - 1)) / 2;
    float x = left + (float)(i % columns) * (tile_width + TILE_GAP);
    float y = top + (float)row * (tile_height + TILE_GAP);

    tile(app, c, st, &shown[i],
         xywh(room.x0 + x, room.y0 + y, tile_width, tile_height));
  }
}

// everyone in the call and every screen shared in it: as a grid, or one of
// them large over a row of the others.
static void tiles(App *app, const Channel *c, const Stage *st,
                  civue_rect room) {
  const Session *s = app->session;
  const Store *store = s->store;
  Tile shown[TILES_MAX];
  VoiceState rung[TILES_MAX];
  size_t count = 0, large = TILES_MAX;
  bool sharing = s->voice_channel_id == c->id && session_sharing(s);

  // the screens first: they are what a call that has some is about.
  for (size_t i = 0; i < store->nvoice_states && count < TILES_MAX; i++) {
    const VoiceState *v = &store->voice_states[i];

    if (v->channel_id == c->id &&
        (v->streaming || (sharing && v->user_id == store->self_id))) {
      shown[count++] = (Tile){.v = v, .screen = true};
    }
  }

  count = people(app, c, shown, rung, count);

  for (size_t i = 0; i < count; i++) {
    if (app->stage_focus == shown[i].v->user_id &&
        app->stage_focus_screen == shown[i].screen) {
      large = i;
    }
  }

  float width = (float)(room.x1 - room.x0), height = (float)(room.y1 - room.y0);

  if (large == TILES_MAX || count == 1 || height < 2 * STRIP) {
    grid(app, c, st, shown, count, room);
    return;
  }

  // the one picked takes the room, the others a row under it.
  Tile first = shown[large];
  float strip = fminf(STRIP, floorf((width - TILE_GAP * (float)(count - 2)) /
                                    (float)(count - 1) * 9 / 16));
  float strip_width = floorf(strip * 16 / 9);
  float left = (width - (float)(count - 1) * strip_width -
                TILE_GAP * (float)(count - 2)) / 2;

  tile(app, c, st, &first,
       xywh(room.x0, room.y0, width, height - strip - TILE_GAP));

  for (size_t i = 0, at = 0; i < count; i++) {
    if (i == large) {
      continue;
    }

    tile(app, c, st, &shown[i],
         xywh(room.x0 + left + (float)at * (strip_width + TILE_GAP),
              room.y1 - strip, strip_width, strip));
    at++;
  }
}

// black over the top of `r`, or over its foot when `up`, easing out as the
// client's gradient does.
static void shade(civue_rect r, bool up, float opacity) {
  static const float STOPS[][2] = {
    {0, 1},        {.19f, .738f},  {.34f, .541f},  {.47f, .382f}, {.565f, .278f},
    {.65f, .194f}, {.73f, .126f},  {.802f, .075f}, {.861f, .042f},
    {.91f, .021f}, {.952f, .008f}, {.982f, .002f}, {1, 0},
  };
  constexpr float BAND = 4;
  float tall = fminf(SHADE, (float)civue_rect_h(r));

  for (float y = 0; y < tall; y += BAND) {
    float at = (y + BAND / 2) / SHADE, alpha = 0;

    for (size_t i = 1; i < countof(STOPS); i++) {
      if (at <= STOPS[i][0]) {
        float along = (at - STOPS[i - 1][0]) / (STOPS[i][0] - STOPS[i - 1][0]);

        alpha = STOPS[i - 1][1] + (STOPS[i][1] - STOPS[i - 1][1]) * along;
        break;
      }
    }

    fill(up ? xywh(r.x0, r.y1 - y - BAND, civue_rect_w(r), BAND)
            : xywh(r.x0, r.y0 + y, civue_rect_w(r), BAND),
         civue_alpha(CIVUE_BLACK, alpha * opacity), 0);
  }
}

// a voice channel the account is not in: who is, and the way in.
static void lobby(App *app, const Channel *c, civue_rect room) {
  const Look *k = &app->look;
  Store *store = app->session->store;
  const VoiceState *in[6];
  size_t count = 0, shown = 0;
  char name[128], who[256];
  bool join = false;

  for (size_t i = 0; i < store->nvoice_states; i++) {
    if (store->voice_states[i].channel_id == c->id) {
      if (shown < countof(in)) {
        in[shown++] = &store->voice_states[i];
      }

      count++;
    }
  }

  store_channel_name(store, c, name, sizeof name);

  if (count == 0) {
    snprintf(who, sizeof who, "No one is currently in voice");
  }
  else if (count == 1) {
    snprintf(who, sizeof who, "%s is currently in voice",
             store_display_name(store, c->guild_id, in[0]->user_id));
  }
  else if (count == 2) {
    snprintf(who, sizeof who, "%s and %s are currently in voice",
             store_display_name(store, c->guild_id, in[0]->user_id),
             store_display_name(store, c->guild_id, in[1]->user_id));
  }
  else {
    snprintf(who, sizeof who,
             "%s, %s, and %zu other%s are currently in voice",
             store_display_name(store, c->guild_id, in[0]->user_id),
             store_display_name(store, c->guild_id, in[1]->user_id),
             count - 2, count == 3 ? "" : "s");
  }

  // the haze the client has behind it, from the top.
  for (float y = 0; y < civue_rect_h(room) * .6f; y += 4) {
    float along = y / ((float)civue_rect_h(room) * .6f);

    fill(xywh(room.x0, room.y0 + y, civue_rect_w(room), 4),
         civue_alpha(k->primary, .22f * (1 - along) * (1 - along)), 0);
  }

  div(key(id("stage-lobby")), absolute, left(0), top(0), size(full), flex,
      flex_col, items_center, justify_center, gap(6), px(4)) {
    if (shown) {
      // four of them are two rows of two.
      div(flex, flex_wrap, justify_center,
          max_w(px(shown == 4 ? 2 * 168 : 3 * 168))) {
        for (size_t i = 0; i < shown; i++) {
          div(key(id_at(id("lobby-tile"), in[i]->user_id)), flex, items_center,
              justify_center, flex_shrink_0, w(px(160)), h(px(90)), m(1),
              rounded(px(TILE_RADIUS)), bg(k->surface)) {
            avatar(app, store_user(store, in[i]->user_id), c->guild_id, 40,
                   false, k->surface);
          }
        }
      }
    }

    div(flex, flex_col, items_center, gap(2), max_w(3_4)) {
      text(name, max_w(full), truncate, text_size(px(24)), line_height(px(30)),
           font_weight(semibold), text_color(CIVUE_WHITE));
      text(who, max_w(full), truncate, text_size(px(14)), line_height(px(18)),
           text_color(k->text));
    }

    if (store_can(store, c, PERM_CONNECT)) {
      div(key(id("stage-join")), flex, items_center, justify_center, h(10),
          px(4), rounded(lg), bg(CIVUE_WHITE), hover(bg(rgb(0xe3e5e8))),
          active(bg(rgb(0xd4d7dc))), text_size(px(14)), line_height(px(18)),
          font_weight(medium), text_color(CIVUE_BLACK), cursor_pointer) {
        join = button().activated;
        text("Join Voice");
      }
    }
    else {
      text("You may not join this channel.", text_size(px(14)),
           line_height(px(18)), text_color(k->faint));
    }
  }

  if (join) {
    voice_join(app, c->id);
  }
}

/* ========================================================================== */
/* the menus: which microphone, which speakers, which camera.                 */
/* ========================================================================== */

static void take_devices(App *app) {
  app->devices_seen = audio_devices_version(civue_window_wake);

  for (size_t kind = 0; kind < countof(app->devices); kind++) {
    audio_devices_free(app->devices[kind], app->ndevices[kind]);
    app->ndevices[kind] =
      audio_devices((AudioKind)kind, &app->devices[kind]);
    audio_default_name((AudioKind)kind, app->default_names[kind],
                       sizeof app->default_names[kind]);
  }
}

void devices_list(App *app) {
  take_devices(app);
  app->voice_side = -1;
}

void devices_follow(App *app) {
  if (app->devices_seen != audio_devices_version(civue_window_wake)) {
    take_devices(app);
  }
}

int device_picked(const App *app, AudioKind kind) {
  const char *id = devices_get(kind);

  for (size_t i = 0; i < app->ndevices[kind]; i++) {
    const AudioDevice *d = &app->devices[kind][i];

    // a camera is always one of the list: the system's when none is picked.
    if (id ? strcmp(d->id, id) == 0
           : kind == AUDIO_CAMERAS &&
               strcmp(d->name, app->default_names[kind]) == 0) {
      return (int)i;
    }
  }

  return -1;
}

static const uint16_t TALLS[] = {720, 1080, 1440};
static const uint8_t PACES[] = {15, 30, 60};

// what discord gives every account, when nothing else was picked.
static uint16_t share_tall(const App *app) {
  return app->share_tall != 0 ? app->share_tall : 720;
}

static uint8_t share_fps(const App *app) {
  return app->share_fps != 0 ? app->share_fps : 30;
}

// how the last screen was shared, kept as "tall fps quiet".
static void share_recall(App *app) {
  static bool recalled;

  if (recalled) {
    return;
  }

  recalled = true;

  char *saved = platform_pref_get("voice_share");
  unsigned tall = 0, fps = 0, quiet = 0;

  if (saved != nullptr &&
      sscanf(saved, "%u %u %u", &tall, &fps, &quiet) == 3) {
    for (size_t i = 0; i < countof(TALLS); i++) {
      if (TALLS[i] == tall) {
        app->share_tall = TALLS[i];
      }
    }

    for (size_t i = 0; i < countof(PACES); i++) {
      if (PACES[i] == fps) {
        app->share_fps = PACES[i];
      }
    }

    app->share_quiet = quiet != 0;
  }

  free(saved);
}

static void share_keep(const App *app) {
  char text[32];

  snprintf(text, sizeof text, "%u %u %u", share_tall(app), share_fps(app),
           app->share_quiet);
  platform_pref_set("voice_share", text);
}

static ScreenOptions share_options(const App *app) {
  return (ScreenOptions){
    .fps = share_fps(app),
    .most_wide = (uint32_t)share_tall(app) * 16 / 9,
    .most_tall = share_tall(app),
    .sound = !app->share_quiet && screen_has_sound(),
  };
}

// kept for the next share, and taken by the one under way where it can.
static void share_set(App *app) {
  ScreenOptions o = share_options(app);

  share_keep(app);
  session_share_adjust(app->session, &o);
}

static void separator(const Look *k) {
  div(flex_shrink_0, h(px(1)), my(1), bg(k->border)) {}
}

// a row that opens the list of a kind beside the menu.
static void device_row(App *app, AudioKind kind, const char *label) {
  const Look *k = &app->look;
  int current = device_picked(app, kind);
  bool open = app->voice_side == (int8_t)kind;
  const char *name =
    current >= 0 ? app->devices[kind][current].name : AUDIO_SYSTEM_DEFAULT;

  div(key(id_at(id("device-row"), kind)), flex, items_center, gap(2),
      flex_shrink_0, h(px(52)), px(2), rounded(lg),
      style(.bg = open ? k->hover : CIVUE_CLEAR), hover(bg(k->hover)),
      cursor_pointer) {
    civue_button_state state = button();

    if (state.activated || state.response.hovered) {
      app->voice_side = (int8_t)kind;
    }

    if (open) {
      app->voice_side_row = here();
    }

    div(flex, flex_col, flex_1, min_w(0)) {
      text(label, truncate, font_weight(medium), text_color(k->strong));
      text(name, truncate, text_size(px(12)), line_height(px(16)),
           text_color(k->subtle));
    }

    icon(mingcute, right_fill, size(4), flex_shrink_0, text_color(k->subtle));
  }
}

static bool radio_row(App *app, civue_id id, const char *name,
                      const char *under, bool on) {
  const Look *k = &app->look;
  bool pressed = false;

  div(key(id), flex, items_center, gap(2), flex_shrink_0, h(px(SIDE_ROW)),
      px(2), rounded(lg), hover(bg(k->hover)), cursor_pointer) {
    pressed = button().activated;

    div(flex, flex_col, flex_1, min_w(0)) {
      text(name, truncate, font_weight(medium), text_color(k->strong));

      if (under && *under) {
        text(under, truncate, text_size(px(12)), line_height(px(16)),
             text_color(k->subtle));
      }
    }

    div(flex, items_center, justify_center, size(5), flex_shrink_0,
        rounded(full), border(2),
        border_color(on ? k->primary : k->border_strong)) {
      if (on) {
        div(size(px(10)), rounded(full), bg(k->primary)) {}
      }
    }
  }

  return pressed;
}

// the devices of the kind open, beside `card`. its rect, empty when none
// is open.
static civue_rect side_list(App *app, civue_rect card) {
  const Look *k = &app->look;
  civue_rect room = overlay_room();
  civue_rect list = {};

  if (app->voice_side < 0) {
    return list;
  }

  AudioKind kind = (AudioKind)app->voice_side;
  bool standard = kind != AUDIO_CAMERAS;
  size_t count = app->ndevices[kind];
  int current = device_picked(app, kind);
  float height = 18 + SIDE_ROW * (float)(count + (standard ? 1 : 0));
  float left = (float)card.x1 + 4;
  float top = fminf((float)app->voice_side_row.y0 - 8,
                    (float)room.y1 - height);

  // on the menu's other side when the screen ends there.
  if (left + SIDE_WIDTH > room.x1) {
    left = (float)card.x0 - 4 - SIDE_WIDTH;
  }

  overlay() {
    div(key(id("device-list")), flex, flex_col, left(px(left)), top(px(top)),
        w(px(SIDE_WIDTH)), p(2), rounded(xl), bg(k->popover), border(1),
        border_color(k->border_strong), shadow(lg), text_size(px(14)),
        line_height(px(18))) {
      list = here();

      if (standard &&
          radio_row(app, id("device-default"), AUDIO_SYSTEM_DEFAULT,
                    app->default_names[kind], current < 0)) {
        devices_set(kind, nullptr);
      }

      for (size_t i = 0; i < count; i++) {
        const AudioDevice *d = &app->devices[kind][i];

        if (radio_row(app, id_at(id("device"), i), d->name, nullptr,
                      current == (int)i)) {
          devices_set(kind, d->id);
        }
      }
    }
  }

  return list;
}

float volume_slider(App *app, civue_id id, float value, float most,
                           bool *let_go) {
  const Look *k = &app->look;

  div(key(id), flex_shrink_0, h(6), mx(2), px(2)) {
    civue_slider_state state = slider(value, 0, most, 0, most / 100);

    if (state.changed) {
      value = (float)state.value;
    }

    *let_go |= state.ended;

    civue_rect track = content();
    double mid = (track.y0 + track.y1) / 2;
    double x = track.x0 + value / most * (track.x1 - track.x0);

    fill(civue_rect_from(track.x0, mid - 2, track.x1, mid + 2),
         k->border_strong, 2);
    fill(civue_rect_from(track.x0, mid - 2, x, mid + 2), k->primary, 2);
    fill(civue_rect_from(x - 8, mid - 8, x + 8, mid + 8), k->strong, 8);
  }

  return value;
}

static void heading(const Look *k, const char *label) {
  text(label, flex_shrink_0, px(2), pt(2), pb(1), font_weight(medium),
       text_color(k->strong));
}

void level_bars(App *app, float level, int bars) {
  const Look *k = &app->look;
  civue_rect r = here();
  // on a scale of decibels: 60 of them.
  float decibels = level > 0 ? 20 * log10f(level) : -100;
  int lit = (int)((decibels + 60) / 60 * (float)bars);
  double step = (r.x1 - r.x0) / bars;

  for (int i = 0; i < bars; i++) {
    fill(civue_rect_from(r.x0 + i * step, r.y0, r.x0 + (i + 1) * step - 2,
                         r.y1),
         i < lit ? k->positive : k->border_strong, 2);
  }
}

static void level_meter(App *app) {
  const Session *s = app->session;

  div(flex_shrink_0, h(4), my(1), mx(2)) {
    level_bars(app, s->voice ? voice_input_level(s->voice) : 0, METER_BARS);
  }

  // it moves without anything else changing.
  civue_window_wake();
}

static void dismiss(App *app, civue_rect card, civue_rect list,
                    civue_rect anchor) {
  civue_ui *ui = civue_ui_current();
  bool outside = ui->input.pressed[0] && ui->input.has_mouse &&
                 !civue_rect_contains(card, ui->input.mouse) &&
                 !civue_rect_contains(list, ui->input.mouse) &&
                 !civue_rect_contains(anchor, ui->input.mouse);

  if (outside || civue_key_pressed(ui, CIVUE_KEY_ESCAPE)) {
    app->popover = POPOVER_NONE;
  }
}

// the microphone's menu over `anchor`: the devices, how loud, and deafen.
static void sound_menu(App *app, civue_rect anchor) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  Session *s = app->session;
  civue_rect card = {};
  bool let_go = false, deafen = false;

  if (app->popover != POPOVER_VOICE_SOUND) {
    return;
  }

  devices_follow(app);

  overlay_room();

  overlay() {
    div(key(id("sound-menu")), flex, flex_col, left(px(anchor.x0)),
        bottom(px(ui->size.y - anchor.y0 + 8)), w(px(MENU_WIDTH)), p(2),
        rounded(xl), bg(k->popover), border(1),
        border_color(k->border_strong), shadow(lg), text_size(px(14)),
        line_height(px(18))) {
      card = here();

      device_row(app, AUDIO_INPUTS, "Input Device");
      device_row(app, AUDIO_OUTPUTS, "Output Device");
      separator(k);

      heading(k, "Input Volume");
      devices_set_input_volume(volume_slider(
        app, id("input-volume"), devices_input_volume(), 1, &let_go));
      heading(k, "Input Level");
      level_meter(app);
      heading(k, "Output Volume");
      devices_set_output_volume(volume_slider(
        app, id("output-volume"), devices_output_volume(), 2, &let_go));
      separator(k);

      div(key(id("deafen-row")), flex, items_center, gap(2), flex_shrink_0,
          h(10), px(2), rounded(lg), hover(bg(k->hover)), cursor_pointer) {
        deafen = button().activated;

        text("Deafen", flex_1, min_w(0), font_weight(medium),
             text_color(k->strong));

        div(flex, items_center, justify_center, size(5), flex_shrink_0,
            rounded(md), border(2),
            border_color(s->voice_deaf ? k->primary : k->border_strong),
            style(.bg = s->voice_deaf ? k->primary : CIVUE_CLEAR),
            text_color(k->on_primary)) {
          if (s->voice_deaf) {
            icon(mingcute, check_fill, size(px(14)));
          }
        }
      }
    }
  }

  if (let_go) {
    devices_save_volumes();
  }

  if (deafen) {
    session_voice_deafen(s, !s->voice_deaf);
  }

  dismiss(app, card, side_list(app, card), anchor);
}

// how loud one of the call is heard, over where it was asked.
static void volume_menu(App *app, const Channel *c) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  Session *s = app->session;
  Snowflake user_id = app->volume_user;
  bool screen = app->volume_screen, let_go = false;
  civue_rect anchor = app->volume_anchor, card = {};
  char percent[8];

  if (app->popover != POPOVER_VOICE_VOLUME || user_id == 0) {
    return;
  }

  civue_rect room = overlay_room();
  float volume = devices_user_volume(user_id, screen);
  float left = fminf((float)anchor.x0, (float)room.x1 - MENU_WIDTH - 8);
  // kept under the top of the window when asked from up there.
  float bottom = fminf((float)(ui->size.y - anchor.y0) + 8,
                       (float)(ui->size.y - room.y0) - 96);

  snprintf(percent, sizeof percent, "%d%%", (int)roundf(volume * 100));

  overlay() {
    div(key(id("volume-menu")), flex, flex_col, gap(2),
        left(px(fmaxf(left, (float)room.x0 + 8))), bottom(px(bottom)),
        w(px(MENU_WIDTH)), p(2), pb(4), rounded(xl), bg(k->popover),
        border(1), border_color(k->border_strong), shadow(lg),
        text_size(px(14)), line_height(px(18))) {
      card = here();

      div(flex, items_center, gap(2), flex_shrink_0, px(2), pt(2)) {
        text(store_display_name(s->store, c->guild_id, user_id), min_w(0),
             truncate, font_weight(medium), text_color(k->strong));
        text(screen ? "Stream Volume" : "User Volume", flex_1, min_w(0),
             truncate, text_color(k->subtle));
        text(percent, flex_shrink_0, text_color(k->subtle));
      }

      volume = volume_slider(app, id("user-volume"), volume, 2, &let_go);
    }
  }

  if (s->voice) {
    voice_set_volume(s->voice, user_id, screen, volume);
  }
  else {
    devices_set_user_volume(user_id, screen, volume);
  }

  if (let_go) {
    devices_save_user_volume(user_id, screen);
  }

  dismiss(app, card, card, anchor);
}

// the sounds of a soundboard that are `guild_id`'s, three to a row. the
// one pressed, or null.
static const BoardSound *board_sounds(App *app, Snowflake guild_id,
                                      const char *title) {
  const Look *k = &app->look;
  const Session *s = app->session;
  const BoardSound *pressed = nullptr;
  size_t count = 0;

  for (size_t i = 0; i < s->nsounds; i++) {
    count += s->sounds[i].guild_id == guild_id;
  }

  if (count == 0) {
    return nullptr;
  }

  text(title, flex_shrink_0, px(1), pt(1), text_size(px(12)),
       line_height(px(16)), font_weight(semibold), text_color(k->subtle));

  div(grid, grid_cols(3), gap(2), flex_shrink_0) {
    for (size_t i = 0; i < s->nsounds; i++) {
      const BoardSound *b = &s->sounds[i];

      if (b->guild_id != guild_id) {
        continue;
      }

      div(key(id_at(id_at(id("board-sound"), guild_id), b->id)), flex,
          items_center, gap(px(6)), h(9), min_w(0), px(2), rounded(lg),
          bg(k->input), border(1), border_color(k->border),
          hover(bg(k->hover)), active(bg(k->pressed)), cursor_pointer) {
        if (button().activated) {
          pressed = b;
        }

        if (b->emoji_id != 0 || b->emoji_name != nullptr) {
          emoji_node(app, b->emoji_id, b->emoji_name, 18);
        }

        text(b->name, flex_1, min_w(0), truncate, font_weight(medium),
             text_color(k->strong));
      }
    }
  }

  return pressed;
}

// the soundboard over `anchor`: the guild's sounds, then discord's own.
static void board_menu(App *app, const Channel *c, civue_rect anchor) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  Session *s = app->session;
  const Guild *guild = store_guild(s->store, c->guild_id);
  const BoardSound *pressed = nullptr;
  civue_rect card = {};

  if (app->popover != POPOVER_VOICE_BOARD) {
    return;
  }

  // asked again while it is open, for a gateway that was not ready.
  session_sounds_want(s, c->guild_id);

  civue_rect room = overlay_room();
  float left = (float)(anchor.x0 + anchor.x1) / 2 - BOARD_WIDTH / 2;

  left = fminf(left, (float)room.x1 - BOARD_WIDTH - 8);

  overlay() {
    div(key(id("board-menu")), flex, flex_col, gap(2),
        left(px(fmaxf(left, (float)room.x0 + 8))),
        bottom(px(ui->size.y - anchor.y0 + 8)), w(px(BOARD_WIDTH)),
        max_h(px(BOARD_TALL)), p(3), rounded(xl), bg(k->popover), border(1),
        border_color(k->border_strong), shadow(lg), text_size(px(14)),
        line_height(px(18)), overflow_y_scroll) {
      card = here();

      text("Soundboard", flex_shrink_0, px(1), text_size(px(16)),
           line_height(px(22)), font_weight(semibold), text_color(k->strong));

      if (s->sound_error) {
        text(s->sound_error, flex_shrink_0, px(1),
             text_color(k->critical_text));
      }

      if (s->nsounds == 0) {
        text("Loading the sounds...", flex_shrink_0, px(1), py(2),
             text_color(k->subtle));
      }

      const BoardSound *own = board_sounds(
        app, c->guild_id, guild && guild->name ? guild->name : "This Server");
      const BoardSound *standard = board_sounds(app, 0, "Discord");

      pressed = own ? own : standard;
    }
  }

  if (pressed) {
    session_sound_send(s, pressed);
  }

  dismiss(app, card, card, anchor);
}

void audio_menu(App *app, civue_rect anchor, AudioKind kind) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  bool input = kind == AUDIO_INPUTS;
  civue_rect card = {};
  bool let_go = false, more = false;

  if (app->popover != (input ? POPOVER_AUDIO_INPUT : POPOVER_AUDIO_OUTPUT)) {
    return;
  }

  devices_follow(app);

  civue_rect room = overlay_room();
  float left = fminf((float)anchor.x0, (float)room.x1 - MENU_WIDTH);

  overlay() {
    div(key(id_at(id("audio-menu"), kind)), flex, flex_col, left(px(left)),
        bottom(px(ui->size.y - anchor.y0 + 8)), w(px(MENU_WIDTH)), p(2),
        rounded(xl), bg(k->popover), border(1),
        border_color(k->border_strong), shadow(lg), text_size(px(14)),
        line_height(px(18))) {
      card = here();

      device_row(app, kind, input ? "Input Device" : "Output Device");
      separator(k);

      if (input) {
        static const char *const PROFILE_NAMES[PROFILES] = {
          [PROFILE_ISOLATION] = "Voice Isolation",
          [PROFILE_STUDIO] = "Studio",
          [PROFILE_CUSTOM] = "Custom",
        };
        VoiceProfile now = devices_profile();

        heading(k, "Input Profile");

        for (int i = 0; i < PROFILES; i++) {
          if (radio_row(app, id_at(id("panel-profile"), i), PROFILE_NAMES[i],
                        nullptr, now == i)) {
            devices_set_profile((VoiceProfile)i);
          }
        }

        separator(k);
        heading(k, "Input Volume");
        devices_set_input_volume(volume_slider(app, id("panel-input-volume"),
                                               devices_input_volume(), 1,
                                               &let_go));

        // the microphone is only heard in a call.
        if (app->session->voice) {
          heading(k, "Input Level");
          level_meter(app);
        }
      }
      else {
        heading(k, "Output Volume");
        devices_set_output_volume(volume_slider(app,
                                                id("panel-output-volume"),
                                                devices_output_volume(), 2,
                                                &let_go));
      }

      separator(k);

      div(key(id("audio-settings")), flex, items_center, gap(2),
          flex_shrink_0, h(10), px(2), rounded(lg), hover(bg(k->hover)),
          cursor_pointer) {
        more = button().activated;

        text("Voice Settings", flex_1, min_w(0), font_weight(medium),
             text_color(k->strong));
        icon(mingcute, settings_3_fill, size(4), flex_shrink_0,
             text_color(k->subtle));
      }
    }
  }

  if (let_go) {
    devices_save_volumes();
  }

  dismiss(app, card, side_list(app, card), anchor);

  if (more) {
    settings_show(app, SETTINGS_VOICE);
  }
}

static void camera_menu(App *app, civue_rect anchor) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  civue_rect card = {};

  if (app->popover != POPOVER_VOICE_CAMERA) {
    return;
  }

  devices_follow(app);

  overlay_room();

  overlay() {
    div(key(id("camera-menu")), flex, flex_col, left(px(anchor.x0)),
        bottom(px(ui->size.y - anchor.y0 + 8)), w(px(MENU_WIDTH)), p(2),
        rounded(xl), bg(k->popover), border(1),
        border_color(k->border_strong), shadow(lg), text_size(px(14)),
        line_height(px(18))) {
      card = here();

      device_row(app, AUDIO_CAMERAS, "Camera");
    }
  }

  dismiss(app, card, side_list(app, card), anchor);
}

// how a screen is shared: how sharp, how smooth, and with what it plays.
// the share under way takes it where the system can, the next one anyway.
static void share_menu(App *app, civue_rect anchor) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  civue_rect card = {};
  bool sound = false;
  char label[32];

  if (app->popover != POPOVER_VOICE_SHARE) {
    return;
  }

  share_recall(app);
  overlay_room();

  overlay() {
    div(key(id("share-menu")), flex, flex_col, left(px(anchor.x0)),
        bottom(px(ui->size.y - anchor.y0 + 8)), w(px(MENU_WIDTH)), p(2),
        rounded(xl), bg(k->popover), border(1),
        border_color(k->border_strong), shadow(lg), text_size(px(14)),
        line_height(px(18))) {
      card = here();

      heading(k, "Resolution");

      for (size_t i = 0; i < countof(TALLS); i++) {
        snprintf(label, sizeof label, "%up", TALLS[i]);

        if (radio_row(app, id_at(id("share-tall"), i), label, nullptr,
                      share_tall(app) == TALLS[i])) {
          app->share_tall = TALLS[i];
          share_set(app);
        }
      }

      separator(k);
      heading(k, "Frame Rate");

      for (size_t i = 0; i < countof(PACES); i++) {
        snprintf(label, sizeof label, "%u FPS", PACES[i]);

        if (radio_row(app, id_at(id("share-fps"), i), label, nullptr,
                      share_fps(app) == PACES[i])) {
          app->share_fps = PACES[i];
          share_set(app);
        }
      }

      if (screen_has_sound()) {
        separator(k);

        div(key(id("share-sound")), flex, items_center, gap(2), flex_shrink_0,
            h(10), px(2), rounded(lg), hover(bg(k->hover)), cursor_pointer) {
          sound = button().activated;

          text("Share Sound", flex_1, min_w(0), font_weight(medium),
               text_color(k->strong));

          div(flex, items_center, justify_center, size(5), flex_shrink_0,
              rounded(md), border(2),
              border_color(app->share_quiet ? k->border_strong : k->primary),
              style(.bg = app->share_quiet ? CIVUE_CLEAR : k->primary),
              text_color(k->on_primary)) {
            if (!app->share_quiet) {
              icon(mingcute, check_fill, size(px(14)));
            }
          }
        }
      }

      if (session_sharing(app->session) && !screen_adjusts()) {
        text("The screen shared now keeps how it started.", px(2), pt(2),
             pb(1), text_size(px(12)), line_height(px(16)),
             text_color(k->faint));
      }
    }
  }

  if (sound) {
    app->share_quiet = !app->share_quiet;
    share_set(app);
  }

  dismiss(app, card, (civue_rect){}, anchor);
}

/* ========================================================================== */
/* the call over the whole window.                                            */
/* ========================================================================== */

static void full_enter(App *app, const Channel *c) {
  civue_ui *ui = civue_ui_current();

  app->call_full = c->id;
  // a window the user made fullscreen stays so after.
  app->call_made_full = !ui->window_fullscreen;
  app->call_seen_full = false;
  ui->toggle_fullscreen = app->call_made_full;
}

static void full_leave(App *app) {
  civue_ui *ui = civue_ui_current();

  if (app->call_made_full && ui->window_fullscreen) {
    ui->toggle_fullscreen = true;
  }

  app->call_full = 0;
  app->call_made_full = false;
  app->call_seen_full = false;
}

/* ========================================================================== */
/* the camera and the share, from wherever their buttons are.                 */
/* ========================================================================== */

void stage_film(App *app, bool on) {
  civue_ui *ui = civue_ui_current();
  Session *s = app->session;

  if (on && s->voice && voice_status(s->voice) == VOICE_CONNECTED) {
    camera_start(ui->gfx, devices_get(AUDIO_CAMERAS), civue_window_wake);
    app->filming = true;
    session_video(s, true);
  }
  else if (!on) {
    session_video(s, false);
    app->filming = false;
    camera_stop();
  }
}

/* ========================================================================== */
/* what to share: the windows and the screens Quarrel may list, each with     */
/* what it shows right now, and how they are shared.                          */
/* ========================================================================== */

typedef struct {
  ScreenSource at;
  // what it shows, null before its first preview.
  Picture *picture;
} Choice;

static struct {
  // what the last look listed.
  Choice *all;
  size_t count;
  // a look answered, and the system lets Quarrel list.
  bool listed, allowed;
  // the screens are shown rather than the windows.
  bool screens;
  // what the user chose, while it is still there.
  bool chosen;
  ScreenSource choice;
} choosing;

static bool same(const ScreenSource *a, const ScreenSource *b) {
  return a->id == b->id && a->window == b->window;
}

static Choice *choice_of(const ScreenSource *source) {
  for (size_t i = 0; i < choosing.count; i++) {
    if (same(&choosing.all[i].at, source)) {
      return &choosing.all[i];
    }
  }

  return nullptr;
}

// what is still there keeps its picture.
static void on_listed(void *, const ScreenSource *sources, size_t count,
                      bool allowed) {
  Choice *next = count != 0 ? calloc(count, sizeof *next) : nullptr;
  bool still = false;

  if (count != 0 && next == nullptr) {
    return;
  }

  for (size_t i = 0; i < count; i++) {
    Choice *before = choice_of(&sources[i]);

    next[i].at = sources[i];

    if (before != nullptr) {
      next[i].picture = before->picture;
      before->picture = nullptr;
    }

    if (choosing.chosen && same(&sources[i], &choosing.choice)) {
      choosing.choice = sources[i];
      still = true;
    }
  }

  for (size_t i = 0; i < choosing.count; i++) {
    picture_free(choosing.all[i].picture);
  }

  free(choosing.all);
  choosing.all = next;
  choosing.count = count;
  choosing.listed = true;
  choosing.allowed = allowed;
  choosing.chosen = still;
  civue_window_wake();
}

static void on_preview(void *, const ScreenSource *source,
                       const VideoFrame *f) {
  Choice *c = choice_of(source);

  if (c == nullptr) {
    return;
  }

  if (c->picture == nullptr) {
    c->picture = picture_new();
  }

  if (c->picture != nullptr) {
    picture_show(c->picture, f);
  }
}

static void choose_open(App *app) {
  ScreenLooks looks = {nullptr, on_listed, on_preview};

  app->share_open = true;
  app->popover = POPOVER_NONE;
  screen_look(&looks);
}

static void choose_close(App *app) {
  screen_unlook();

  for (size_t i = 0; i < choosing.count; i++) {
    picture_free(choosing.all[i].picture);
  }

  free(choosing.all);
  choosing.all = nullptr;
  choosing.count = 0;
  choosing.listed = choosing.chosen = false;
  app->share_open = false;
}

// shadcn's tabs: a muted list 36 tall, 3 of padding, the active one on a
// field's ground and edge. true when pressed while off.
static bool choose_tab(App *app, civue_id id, const char *label, bool on) {
  const Look *k = &app->look;
  bool pressed = false;

  div(key(id), flex, items_center, justify_center, h(full), px(3), rounded(lg),
      border(1), border_color(on ? k->border_strong : CIVUE_CLEAR),
      style(.bg = on ? k->field : CIVUE_CLEAR),
      text_color(on ? k->strong : k->subtle), hover(text_color(k->strong)),
      text_size(px(14)), line_height(px(20)), font_weight(medium),
      cursor_pointer) {
    pressed = button().activated && !on;
    text(label, whitespace_nowrap);
  }

  return pressed;
}

// one of what can be shared, `width` wide: what it shows over its name.
// true when pressed twice, which shares it at once.
static bool choice(App *app, Choice *c, float width) {
  const Look *k = &app->look;
  bool on = choosing.chosen && same(&c->at, &choosing.choice);
  bool twice = false;
  uint32_t wide = 0, tall = 0;
  civue_texture picture =
    c->picture != nullptr ? picture_texture(c->picture, &wide, &tall) : 0;

  div(key(id_at(id(c->at.window ? "share-window" : "share-screen"), c->at.id)),
      flex, flex_col, gap(2), flex_shrink_0, w(px(width)), p(2), rounded(xl),
      border(2), border_color(on ? k->primary : CIVUE_CLEAR),
      style(.bg = on ? k->hover : CIVUE_CLEAR), hover(bg(k->hover)),
      cursor_pointer) {
    civue_button_state state = button();

    if (state.activated) {
      choosing.chosen = true;
      choosing.choice = c->at;
    }

    twice = state.response.double_clicked;

    div(flex, items_center, justify_center, flex_shrink_0, w(full),
        h(px(floorf((width - 20) * 9 / 16))), rounded(lg), bg(CIVUE_BLACK),
        overflow_hidden) {
      if (picture != 0 && wide != 0 && tall != 0) {
        show(picture, wide, tall, here(), true);
      }
      else {
        glyph(c->at.window ? CIVUE_ICON(mingcute, layout_fill)
                           : CIVUE_ICON(mingcute, monitor_fill),
              24, k->faint);
      }
    }

    div(flex, flex_col, flex_shrink_0, min_w(0), px(1)) {
      text(c->at.name, truncate, font_weight(medium), text_color(k->strong));

      if (c->at.window) {
        text(c->at.app, truncate, text_size(px(12)), line_height(px(16)),
             text_color(k->subtle));
      }
    }
  }

  return twice;
}

// the windows or the screens, `width` wide. true when one is to be shared
// at once.
static bool choices(App *app, float width) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  float tall = fmaxf(fminf(CHOOSE_TALL, (float)ui->size.y - 380), 120);
  float each = floorf((width - 8 * (CHOOSE_COLUMNS - 1)) / CHOOSE_COLUMNS);
  size_t shown = 0;
  bool go = false;

  div(key(id("share-choices")), flex, flex_wrap, items_start, content_start,
      gap(2), flex_shrink_0, h(px(tall)), overflow_y_scroll,
      scrollbars(&app->thin_bars)) {
    for (size_t i = 0; i < choosing.count; i++) {
      if (choosing.all[i].at.window == choosing.screens) {
        continue;
      }

      go |= choice(app, &choosing.all[i], each);
      shown++;
    }

    if (shown == 0) {
      div(flex, items_center, justify_center, size(full)) {
        text(!choosing.listed    ? "Looking at what can be shared..."
             : choosing.screens ? "No screen can be shared."
                                : "No window can be shared.",
             text_color(k->faint));
      }
    }
  }

  return go;
}

// the system keeps what there is from Quarrel: how to let it, and the
// other way to share.
static void choose_refused(App *app) {
  const Look *k = &app->look;

  div(flex, flex_col, items_center, justify_center, gap(3), flex_shrink_0,
      h(px(200)), px(6), rounded(xl), bg(k->surface)) {
    glyph(CIVUE_ICON(mingcute, monitor_fill), 28, k->faint);
    text("Quarrel may not see your screens and windows. Let it record the "
         "screen in the system's settings, then open Quarrel again, or "
         "choose in the system's picker.",
         text_center, text_color(k->subtle));

    if (form_button_small(app, id("share-allow"), "Open System Settings",
                          BUTTON_SECONDARY, false)) {
      screen_allow();
    }
  }
}

// a title and the choices of a kind in a row, as the tabs. the index
// pressed, -1 for none.
static int choose_among(App *app, civue_id id, const char *title,
                        const char *const *names, size_t count, size_t on) {
  const Look *k = &app->look;
  int pressed = -1;

  div(flex, flex_col, gap(2), flex_shrink_0) {
    text(title, font_weight(medium), text_color(k->strong));

    div(flex, items_center, flex_shrink_0, h(9), p(px(3)), rounded(lg),
        bg(k->surface_high)) {
      for (size_t i = 0; i < count; i++) {
        if (choose_tab(app, id_at(id, i), names[i], i == on)) {
          pressed = (int)i;
        }
      }
    }
  }

  return pressed;
}

// how sharp, how smooth, and with what it plays.
static void choose_how(App *app) {
  const Look *k = &app->look;
  char talls[countof(TALLS)][8], paces[countof(PACES)][8];
  const char *tall_names[countof(TALLS)], *pace_names[countof(PACES)];
  size_t tall = 0, pace = 0;
  bool sound = false;

  for (size_t i = 0; i < countof(TALLS); i++) {
    snprintf(talls[i], sizeof talls[i], "%up", TALLS[i]);
    tall_names[i] = talls[i];
    tall = share_tall(app) == TALLS[i] ? i : tall;
  }

  for (size_t i = 0; i < countof(PACES); i++) {
    snprintf(paces[i], sizeof paces[i], "%u FPS", PACES[i]);
    pace_names[i] = paces[i];
    pace = share_fps(app) == PACES[i] ? i : pace;
  }

  div(flex, flex_wrap, items_end, gap_x(6), gap_y(3), flex_shrink_0) {
    int picked = choose_among(app, id("share-dialog-tall"), "Resolution",
                              tall_names, countof(TALLS), tall);

    if (picked >= 0) {
      app->share_tall = TALLS[picked];
      share_keep(app);
    }

    picked = choose_among(app, id("share-dialog-fps"), "Frame Rate",
                          pace_names, countof(PACES), pace);

    if (picked >= 0) {
      app->share_fps = PACES[picked];
      share_keep(app);
    }

    if (screen_has_sound()) {
      div(key(id("share-dialog-sound")), flex, items_center, gap(2), h(9),
          cursor_pointer) {
        sound = button().activated;
        sound |= form_checkbox(app, id("share-dialog-sound-box"),
                               !app->share_quiet);
        text("Share Sound", font_weight(medium), text_color(k->strong));
      }
    }
  }

  if (sound) {
    app->share_quiet = !app->share_quiet;
    share_keep(app);
  }
}

void share_dialog(App *app) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  Session *s = app->session;
  bool close = false, go = false, system = false;

  if (!app->share_open) {
    return;
  }

  float width = fminf(CHOOSE_WIDTH, (float)ui->size.x - 32);
  bool refused = choosing.listed && !choosing.allowed;

  overlay() {
    div(key(id("share-backdrop")), left(0), top(0), w(px(ui->size.x)),
        h(px(ui->size.y)), flex, items_center, justify_center, bg(k->scrim)) {
      close = button().activated;

      div(key(id("share-dialog")), flex, flex_col, gap(4), w(px(width)), p(6),
          rounded(px(DIALOG_RADIUS)), bg(k->dialog), border(1),
          border_color(k->border), shadow(lg), text_color(k->text),
          text_size(px(14)), line_height(px(20))) {
        // a press on the dialog is not one on what is behind it.
        button();

        dialog_header(k, "Share Your Screen",
                      "Choose what the call sees, and how.");

        if (refused) {
          choose_refused(app);
        }
        else {
          div(flex, items_center, self_start, flex_shrink_0, h(9), p(px(3)),
              rounded(lg), bg(k->surface_high)) {
            if (choose_tab(app, id("share-tab-windows"), "Applications",
                           !choosing.screens)) {
              choosing.screens = false;
            }

            if (choose_tab(app, id("share-tab-screens"), "Screens",
                           choosing.screens)) {
              choosing.screens = true;
            }
          }

          go = choices(app, width - 48);
        }

        choose_how(app);

        div(flex, items_center, gap(2), flex_shrink_0) {
          system = form_button(app, id("share-system"), "Use System Picker",
                               BUTTON_LINK, false);

          div(flex_1) {}

          close |= form_button(app, id("share-cancel"), "Cancel",
                               BUTTON_OUTLINE, false);
          go |= form_button(app, id("share-go"), "Go Live", BUTTON_PRIMARY,
                            refused || !choosing.chosen);
        }
      }
    }
  }

  if (civue_key_pressed(ui, CIVUE_KEY_ESCAPE)) {
    close = true;
  }

  if (system || (go && choosing.chosen)) {
    ScreenOptions o = share_options(app);

    o.chosen = !system;
    o.source = choosing.choice;
    choose_close(app);
    session_share(s, &o);
  }
  else if (close) {
    choose_close(app);
  }
}

void stage_share(App *app) {
  Session *s = app->session;

  if (session_sharing(s)) {
    session_share_stop(s);
    return;
  }

  share_recall(app);

  if (screen_lists()) {
    choose_open(app);
    return;
  }

  ScreenOptions o = share_options(app);

  session_share(s, &o);
}

void stage_follow(App *app) {
  civue_ui *ui = civue_ui_current();
  Session *s = app->session;

  // the call ended while the dialog asked what to share, whatever the
  // window shows by now.
  if (app->share_open &&
      (s->voice == nullptr || voice_status(s->voice) != VOICE_CONNECTED ||
       session_sharing(s))) {
    choose_close(app);
  }

  // the call asked for with its camera is filmed once it is there.
  if (app->film_pending != 0) {
    if (s->voice_channel_id != app->film_pending) {
      app->film_pending = 0;
    }
    else if (s->voice && voice_status(s->voice) == VOICE_CONNECTED) {
      app->film_pending = 0;
      stage_film(app, true);
    }
  }

  if (app->call_full != 0) {
    const Channel *on = app->settings_open ? nullptr : app_channel(app);

    app->call_seen_full |= app->call_made_full && ui->window_fullscreen;

    // the call ended, something else shows, or the user gave the screen
    // back through the system.
    if (on == nullptr || on->id != app->call_full ||
        s->voice_channel_id != app->call_full ||
        (app->call_seen_full && !ui->window_fullscreen)) {
      full_leave(app);
    }
  }

  if (!app->filming) {
    return;
  }

  Session *filming = session_filming();

  // the call ended, or the system does not let Quarrel film.
  if (filming == nullptr || camera_denied()) {
    if (filming != nullptr) {
      session_video(filming, false);
    }

    app->filming = false;
    camera_stop();
    return;
  }

  camera_follow(devices_get(AUDIO_CAMERAS));
}

void camera_rest(App *app) {
  if (!app->filming) {
    camera_stop();
  }
}

/* ========================================================================== */
/* the tray under the tiles, as the client's: the microphone and the camera   */
/* in a group, the share in another, then the way out.                        */
/* ========================================================================== */

// how a button of the tray is lit: not, as something off that should be
// on, or as something that is sent.
typedef enum : uint8_t {
  TONE_PLAIN,
  TONE_RED,
  TONE_GREEN,
} Tone;

static civue_color tone_ink(const Look *k, Tone tone) {
  return tone == TONE_RED     ? k->critical_text
         : tone == TONE_GREEN ? k->positive_text
                              : k->strong;
}

// the ground of a button of the tray, `lit` while pointed at or open.
static civue_color tone_ground(const Look *k, Tone tone, bool lit) {
  switch (tone) {
    case TONE_RED:
      return civue_alpha(k->critical_text, lit ? .16f : .12f);
    case TONE_GREEN:
      return civue_alpha(k->positive_text, lit ? .24f : .12f);
    default:
      return lit ? k->hover : CIVUE_CLEAR;
  }
}

// a button of the tray, 40 points high, its corners `round` by side. true
// when pressed.
static bool tray_button(App *app, civue_id id, civue_icon icon, float width,
                        float icon_size, Tone tone, bool lit,
                        const float round[4], const char *label) {
  const Look *k = &app->look;
  bool pressed = false;

  div(key(id), flex, items_center, justify_center, flex_shrink_0, w(px(width)),
      h(10),
      style(.radius = {civue_px(round[0]), civue_px(round[1]),
                       civue_px(round[2]), civue_px(round[3])},
            .bg = tone_ground(k, tone, lit)),
      active(bg(tone == TONE_PLAIN ? k->pressed
                                   : tone_ground(k, tone, true))),
      cursor_pointer) {
    civue_button_state state = button();

    pressed = state.activated;
    glyph(icon, icon_size, tone_ink(k, tone));

    if (label) {
      hint(app, id, &state.response, label, CIVUE_TOOLTIP_ABOVE);
    }
  }

  return pressed;
}

// a button and the arrow that opens its menu, attached. true when the
// button was pressed, the pair's rect in `anchor`.
static bool tray_pair(App *app, civue_id id, civue_icon icon, Tone tone,
                      const char *label, Popover popover, civue_rect *anchor) {
  civue_ui *ui = civue_ui_current();
  bool open = app->popover == popover;
  bool pressed = false;

  div(key(id), flex, items_center, flex_shrink_0, gap(px(1))) {
    *anchor = here();

    // both light up under the pointer, and while the menu is open.
    bool lit = open || (ui->input.has_mouse &&
                        civue_rect_contains(*anchor, ui->input.mouse));

    pressed = tray_button(app, id_at(id, 1), icon, 40, 20, tone, lit,
                          (float[4]){8, 0, 0, 8}, open ? nullptr : label);

    if (tray_button(app, id_at(id, 2),
                    open ? CIVUE_ICON(mingcute, up_fill)
                         : CIVUE_ICON(mingcute, down_fill),
                    20, 16, tone, lit, (float[4]){0, 8, 8, 0}, nullptr)) {
      app_toggle(app, popover);

      if (app->popover == popover) {
        devices_list(app);
      }
    }
  }

  return pressed;
}

// the wide button that joins, declines or leaves a call. true when pressed.
static bool tray_wide(App *app, civue_id id, civue_icon icon, bool join,
                      const char *label) {
  const Look *k = &app->look;
  bool pressed = false;

  div(key(id), flex, items_center, justify_center, flex_shrink_0, w(px(66)),
      h(px(50)), rounded(xl), border(1), border_color(k->border),
      bg(join ? k->positive : k->danger),
      hover(bg(join ? k->positive_hover : k->danger_hover)),
      active(bg(join ? k->positive_active : k->danger_active)),
      cursor_pointer) {
    civue_button_state state = button();

    pressed = state.activated;
    glyph(icon, 20, join ? k->on_positive : k->on_danger);
    hint(app, id, &state.response, label, CIVUE_TOOLTIP_ABOVE);
  }

  return pressed;
}

// a button at an end of the tray's row: an icon alone. true when pressed,
// where it is in `at` unless null.
static bool edge_button(App *app, civue_id id, civue_icon icon,
                        const char *label, civue_rect *at) {
  const Look *k = &app->look;
  bool pressed = false;

  div(key(id), flex, items_center, justify_center, flex_shrink_0, size(8),
      text_color(k->subtle), hover(text_color(CIVUE_WHITE)), cursor_pointer) {
    civue_button_state state = button();

    if (at) {
      *at = here();
    }

    pressed = state.activated;
    civue_node_icon(civue_ui_current(), icon,
                    &CIVUE_NODE_STYLE(.w = civue_px(24), .h = civue_px(24)));
    hint(app, id, &state.response, label, CIVUE_TOOLTIP_ABOVE);
  }

  return pressed;
}

// the tray of a call the account is in.
static void tray(App *app, const Channel *c, civue_rect *sound,
                 civue_rect *camera, civue_rect *share, civue_rect *board) {
  const Look *k = &app->look;
  Session *s = app->session;
  Store *store = s->store;
  bool muted = s->voice_mute || s->voice_deaf;
  // pictures need the call to be there, and the channel to allow them.
  bool may = store_can(store, c, PERM_STREAM);
  bool live = s->voice && voice_status(s->voice) == VOICE_CONNECTED;
  bool filming = s->voice_video, sharing = session_sharing(s);
  const char *film_label = !may ? "You may not share video here"
                           : camera_denied() ? "Quarrel may not use the camera"
                           : filming ? "Turn Off Camera"
                                     : "Turn On Camera";
  const char *share_label = !may ? "You may not share video here"
                            : sharing ? "Stop Sharing"
                                      : "Share Your Screen";

  div(flex, items_center, gap(2), flex_shrink_0, p(1), rounded(xl),
      bg(k->surface_high), border(1), border_color(k->border)) {
    if (tray_pair(app, id("stage-sound"),
                  muted ? CIVUE_ICON(mingcute, mic_off_fill)
                        : CIVUE_ICON(mingcute, mic_fill),
                  muted ? TONE_RED : TONE_PLAIN, muted ? "Unmute" : "Mute",
                  POPOVER_VOICE_SOUND, sound)) {
      session_voice_mute(s, !muted);
    }

    if (tray_pair(app, id("stage-camera"),
                  filming ? CIVUE_ICON(mingcute, camcorder_fill)
                          : CIVUE_ICON(mingcute, camcorder_off_fill),
                  filming ? TONE_GREEN : TONE_PLAIN, film_label,
                  POPOVER_VOICE_CAMERA, camera) &&
        may && live) {
      stage_film(app, !filming);
    }
  }

  div(flex, items_center, gap(2), flex_shrink_0, p(1), rounded(xl),
      bg(k->surface_high), border(1), border_color(k->border)) {
    if (tray_pair(app, id("stage-share"), CIVUE_ICON(mingcute, monitor_fill),
                  sharing ? TONE_GREEN : TONE_PLAIN, share_label,
                  POPOVER_VOICE_SHARE, share) &&
        may && live) {
      stage_share(app);
    }

    // sounds are played to a guild's channel, where its roles allow it.
    if (c->guild_id != 0 && store_can(store, c, PERM_USE_SOUNDBOARD)) {
      bool open = app->popover == POPOVER_VOICE_BOARD;

      div(flex_shrink_0) {
        *board = here();

        if (tray_button(app, id("stage-board"),
                        CIVUE_ICON(mingcute, music_fill), 40, 20, TONE_PLAIN,
                        open, (float[4]){8, 8, 8, 8},
                        open ? nullptr : "Soundboard")) {
          app_toggle(app, POPOVER_VOICE_BOARD);
          str_set(&s->sound_error, nullptr);
        }
      }
    }
  }

  if (tray_wide(app, id("stage-leave"), CIVUE_ICON(mingcute, phone_off_fill),
                false, "Disconnect")) {
    if (app->call_full) {
      full_leave(app);
    }

    session_voice_leave(s);
  }
}

// the tray of a private channel's call the account is not in: the ways in,
// filmed or not, and the way to turn it down while it rings.
static void tray_outside(App *app, const Channel *c) {
  Session *s = app->session;
  const PrivateCall *call = store_call(s->store, c->id);

  if (tray_wide(app, id("stage-join-video"),
                CIVUE_ICON(mingcute, camcorder_fill), true,
                "Join Video Call")) {
    app->film_pending = c->id;
    voice_join(app, c->id);
  }

  if (tray_wide(app, id("stage-join"), CIVUE_ICON(mingcute, phone_fill), true,
                "Join Voice Call")) {
    voice_join(app, c->id);
  }

  if (call && call_rings(s->store, call) &&
      tray_wide(app, id("stage-decline"), CIVUE_ICON(mingcute, phone_off_fill),
                false, "Decline")) {
    session_call_decline(s, c->id);
  }
}

// how much of what is around the tiles shows: all of it while the pointer
// moves over the call or a menu of it is open, none once it rested or
// left. a call that does not `hide` always shows it.
static float stage_shown(App *app, civue_rect r, bool hides) {
  civue_ui *ui = civue_ui_current();
  double *moved =
    civue_memory(ui, id("stage-moved"), sizeof *moved, nullptr);
  bool hovered = ui->input.has_mouse && civue_rect_contains(r, ui->input.mouse);
  bool menu = app->popover == POPOVER_VOICE_SOUND ||
              app->popover == POPOVER_VOICE_CAMERA ||
              app->popover == POPOVER_VOICE_SHARE ||
              app->popover == POPOVER_VOICE_VOLUME ||
              app->popover == POPOVER_VOICE_BOARD ||
              (app->popover == POPOVER_INVITE && app->invite_from_call);

  if (hovered &&
      (civue_pointer_moved(ui) || ui->input.pressed[0] || *moved == 0)) {
    *moved = ui->now;
  }

  double rested = ui->now - *moved;
  bool on = !hides || menu || (hovered && rested < IDLE_SECONDS);

  if (hides && !menu && hovered && rested < IDLE_SECONDS) {
    civue_request_repaint_after(ui, IDLE_SECONDS - rested + .01);
  }

  if (ui->reduce_motion) {
    return on ? 1 : 0;
  }

  return civue_animate(ui, id("stage-shown"), on ? 1 : 0, IDLE_FADE);
}

void voice_stage(App *app, Channel *c, CallLayout layout) {
  const Look *k = &app->look;
  civue_ui *ui = civue_ui_current();
  Session *s = app->session;
  Store *store = s->store;
  const PrivateCall *call = store_call(store, c->id);
  bool direct = channel_is_private(c);
  bool full = app->call_full == c->id;
  civue_color ground = layout == CALL_MINIMUM ? k->surface_high : CIVUE_BLACK;
  civue_rect sound = {}, camera = {}, share = {}, board = {};
  Stage st = {.layout = layout, .here_now = s->voice_channel_id == c->id};
  bool anyone = call && call->nringing;
  bool chat = false, whole = false, invite = false, loud = false;
  civue_rect invite_at = {}, loud_at = {};
  // whose volume the call's own button sets: who is shown large, or the
  // only other one there.
  Snowflake heard = app->stage_focus;
  bool heard_screen = app->stage_focus_screen;
  size_t others = 0;

  for (size_t i = 0; i < store->nvoice_states; i++) {
    const VoiceState *v = &store->voice_states[i];

    if (v->channel_id != c->id) {
      continue;
    }

    anyone = true;

    if (v->user_id != store->self_id && app->stage_focus == 0) {
      heard = others++ == 0 ? v->user_id : 0;
    }
  }

  if (heard == store->self_id) {
    heard = 0;
  }

  div(key(id("stage")), relative, flex_1, min_h(0), w(full)) {
    civue_rect r = here();
    float wide = (float)civue_rect_w(r), tall = (float)civue_rect_h(r);
    // a band of avatars has no room to hide anything in.
    bool hides = st.here_now && layout != CALL_MINIMUM;

    st.shown = stage_shown(app, r, hides);

    // what was faded out comes back from a little further.
    float away = ui->reduce_motion ? 0 : (1 - st.shown) * 8;

    if (!direct && !st.here_now) {
      lobby(app, c, r);
    }
    else if (layout == CALL_MINIMUM) {
      faces(app, c, r, ground);
    }
    else if (anyone) {
      div(key(id("stage-tiles")), absolute, left(0), top(0), size(full)) {
        tiles(app, c, &st,
              xywh(TILES_SIDE, TILES_TOP, wide - 2 * TILES_SIDE,
                   tall - TILES_TOP - TILES_FOOT));
      }
    }

    if (hides && st.shown > 0) {
      shade(r, false, st.shown);
      shade(r, true, st.shown);
    }

    div(key(id("stage-top")), absolute, left(0), right(0), top(px(-away)),
        flex, flex_col) {
      faded(st.shown) {
        chat_header(app, c, true);
      }
    }

    div(key(id("stage-foot")), absolute, left(0), right(0),
        bottom(px(TRAY_EDGE - away)), flex, flex_col, items_center, gap(3),
        px(px(TRAY_EDGE)), text_size(px(14)), line_height(px(18))) {
      faded(st.shown) {
        // why discord refused or ended a stream.
        if (st.here_now && session_stream_error(s)) {
          text(session_stream_error(s), max_w(full), truncate,
               text_color(k->critical_text));
        }

        div(flex, items_center, w(full)) {
          div(flex, items_center, gap(5), flex_1, min_w(0)) {
            // a private call with pictures gives its chat away, and takes
            // it back.
            if (direct && hides) {
              bool hidden = full || layout == CALL_NO_CHAT;

              chat = edge_button(app, id("stage-chat"),
                                 hidden ? CIVUE_ICON(mingcute, up_fill)
                                        : CIVUE_ICON(mingcute, down_fill),
                                 hidden ? "Show Chat" : "Hide Chat", nullptr);
            }

            if (!direct && hides &&
                store_can(store, c, PERM_CREATE_INSTANT_INVITE)) {
              invite = edge_button(app, id("stage-invite"),
                                   CIVUE_ICON(mingcute, user_add_fill),
                                   "Invite", &invite_at);
            }
          }

          div(flex, items_center, justify_center, gap(3), flex_shrink_0) {
            if (st.here_now) {
              tray(app, c, &sound, &camera, &share, &board);
            }
            else if (direct) {
              tray_outside(app, c);
            }
          }

          div(flex, items_center, justify_end, gap(5), flex_1, min_w(0)) {
            if (hides && heard != 0) {
              loud = edge_button(app, id("stage-volume"),
                                 CIVUE_ICON(mingcute, volume_fill),
                                 heard_screen ? "Stream Volume" : "User Volume",
                                 &loud_at);
            }

            if (hides) {
              whole = edge_button(
                app, id("stage-full"),
                full ? CIVUE_ICON(mingcute, fullscreen_exit_fill)
                     : CIVUE_ICON(mingcute, fullscreen_fill),
                full ? "Exit Full Screen" : "Full Screen", nullptr);
            }
          }
        }
      }
    }
  }

  if (st.here_now) {
    sound_menu(app, sound);
    camera_menu(app, camera);
    share_menu(app, share);
    volume_menu(app, c);
    board_menu(app, c, board);
  }

  if (app->invite_from_call) {
    invite_card(app, invite_at, true);
  }

  if (invite) {
    bool open = app->popover == POPOVER_INVITE && app->invite_from_call;

    app->popover = open ? POPOVER_NONE : POPOVER_INVITE;
    app->invite_copied = false;
    app->invite_from_call = true;
    session_create_invite(s, c->guild_id);
  }

  if (loud) {
    bool open = app->popover == POPOVER_VOICE_VOLUME &&
                app->volume_user == heard && app->volume_screen == heard_screen;

    app->popover = open ? POPOVER_NONE : POPOVER_VOICE_VOLUME;
    app->volume_user = heard;
    app->volume_screen = heard_screen;
    // the card's right side under the button's.
    app->volume_anchor = loud_at;
    app->volume_anchor.x0 = loud_at.x1 - MENU_WIDTH;
  }

  if (full && app->popover == POPOVER_NONE &&
      civue_key_pressed(ui, CIVUE_KEY_ESCAPE)) {
    whole = true;
  }

  if (chat) {
    // out of the whole window, the chat comes back under the call.
    app->call_no_chat = full ? false : !app->call_no_chat;

    if (full) {
      full_leave(app);
    }
  }
  else if (whole && full) {
    full_leave(app);
  }
  else if (whole) {
    full_enter(app, c);
  }
}
