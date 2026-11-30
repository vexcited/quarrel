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
constexpr size_t TILES_MAX = 50;
// how tall the others are under the tile that is shown large.
constexpr float STRIP = 108;
constexpr float MENU_WIDTH = 288;
constexpr float SIDE_WIDTH = 280;
constexpr float SIDE_ROW = 40;
constexpr int METER_BARS = 28;

/* ========================================================================== */
/* who is in the call: each with what their camera films, and beside them     */
/* the screens that are shared.                                               */
/* ========================================================================== */

typedef struct {
  const VoiceState *v;
  // rung to join rather than in the call, and the screen they share rather
  // than them.
  bool rung, screen;
} Tile;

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

static void tile(App *app, const Channel *c, const Tile *t, civue_rect at) {
  const Look *k = &app->look;
  Session *s = app->session;
  Store *store = s->store;
  const VoiceState *v = t->v;
  float height = (float)(at.y1 - at.y0);
  float face = fminf(fmaxf(height * 0.3f, 32), 96);
  bool here_now = s->voice && s->voice_channel_id == c->id;
  bool self = v->user_id == store->self_id;
  bool speaking =
    !t->screen && here_now && voice_speaking(s->voice, v->user_id);
  const LiveStream *live =
    t->screen && here_now ? session_stream(s, v->user_id) : nullptr;
  civue_texture picture = 0;
  uint32_t wide = 0, tall = 0;

  if (t->screen) {
    picture = live && !self
                ? voice_picture(live->voice, v->user_id, &wide, &tall)
                : 0;
  }
  else if (here_now && self) {
    picture = s->voice_video ? camera_picture(&wide, &tall) : 0;
  }
  else if (here_now && v->video) {
    picture = voice_picture(s->voice, v->user_id, &wide, &tall);
  }

  div(key(id_at(id(t->screen ? "tile-screen" : "tile"), v->user_id)), absolute,
      left(px(at.x0)), top(px(at.y0)), w(px(at.x1 - at.x0)), h(px(height)),
      flex, items_center, justify_center, rounded(xl),
      bg(t->screen ? CIVUE_BLACK : k->surface), overflow_hidden,
      cursor_pointer) {
    civue_rect r = here();

    if (button().activated) {
      focus(app, t);
    }

    if (picture != 0 && wide != 0 && tall != 0) {
      show(picture, wide, tall, r, t->screen);
    }
    else if (t->screen) {
      screen_waits(app, c, t, live, face, height < 160);
    }
    else {
      avatar(app, store_user(store, v->user_id), c->guild_id, face, false,
             k->surface);
    }

    if (t->rung) {
      div(absolute, left(0), top(0), size(full), bg(rgba(0x00000099))) {}
    }

    div(absolute, left(2), bottom(2), flex, items_center, gap(1p5), h(7), px(2),
        rounded(lg), bg(rgba(0x000000b3)), max_w(2_3)) {
      if (t->screen) {
        glyph(CIVUE_ICON(mingcute, monitor_fill), 14, CIVUE_WHITE);
      }
      else if (t->rung) {
        glyph(CIVUE_ICON(mingcute, phone_outgoing_fill), 14, k->faint);
      }
      else if (v->deafened) {
        glyph(CIVUE_ICON(mingcute, headphone_off_fill), 14, k->critical_text);
      }
      else if (v->muted) {
        glyph(CIVUE_ICON(mingcute, mic_off_fill), 14, k->critical_text);
      }

      text(store_display_name(store, c->guild_id, v->user_id), min_w(0),
           truncate, text_size(px(14)), line_height(px(18)),
           font_weight(medium), text_color(CIVUE_WHITE));
    }

    if (live) {
      screen_close(app, t);
    }

    if (speaking) {
      stroke(r, k->positive, 2, 12);
    }
  }
}

// tiles of 16 by 9 as a grid in `room`, as large as it allows.
static void grid(App *app, const Channel *c, const Tile *shown, size_t count,
                 civue_rect room) {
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

    tile(app, c, &shown[i],
         xywh(room.x0 + x, room.y0 + y, tile_width, tile_height));
  }
}

// everyone in the call and every screen shared in it: as a grid, or one of
// them large over a row of the others.
static void tiles(App *app, const Channel *c, civue_rect room) {
  const Session *s = app->session;
  const Store *store = s->store;
  const PrivateCall *call = store_call(store, c->id);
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

  for (size_t i = 0; i < store->nvoice_states && count < TILES_MAX; i++) {
    if (store->voice_states[i].channel_id == c->id) {
      shown[count++] = (Tile){.v = &store->voice_states[i]};
    }
  }

  // who a private channel's call rings comes after who is in it.
  for (size_t i = 0; call && i < call->nringing && count < TILES_MAX; i++) {
    const VoiceState *in = store_voice_state(store, call->ringing[i]);

    if (!in || in->channel_id != c->id) {
      rung[count] = (VoiceState){.user_id = call->ringing[i]};
      shown[count] = (Tile){.v = &rung[count], .rung = true};
      count++;
    }
  }

  for (size_t i = 0; i < count; i++) {
    if (app->stage_focus == shown[i].v->user_id &&
        app->stage_focus_screen == shown[i].screen) {
      large = i;
    }
  }

  float width = (float)(room.x1 - room.x0), height = (float)(room.y1 - room.y0);

  if (large == TILES_MAX || count == 1 || height < 2 * STRIP) {
    grid(app, c, shown, count, room);
    return;
  }

  // the one picked takes the room, the others a row under it.
  Tile first = shown[large];
  float strip = fminf(STRIP, floorf((width - TILE_GAP * (float)(count - 2)) /
                                    (float)(count - 1) * 9 / 16));
  float strip_width = floorf(strip * 16 / 9);
  float left = (width - (float)(count - 1) * strip_width -
                TILE_GAP * (float)(count - 2)) / 2;

  tile(app, c, &first,
       xywh(room.x0, room.y0, width, height - strip - TILE_GAP));

  for (size_t i = 0, at = 0; i < count; i++) {
    if (i == large) {
      continue;
    }

    tile(app, c, &shown[i],
         xywh(room.x0 + left + (float)at * (strip_width + TILE_GAP),
              room.y1 - strip, strip_width, strip));
    at++;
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

// how a screen is shared, for the next time one is: how sharp, how smooth,
// and with what it plays.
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
          share_keep(app);
        }
      }

      separator(k);
      heading(k, "Frame Rate");

      for (size_t i = 0; i < countof(PACES); i++) {
        snprintf(label, sizeof label, "%u FPS", PACES[i]);

        if (radio_row(app, id_at(id("share-fps"), i), label, nullptr,
                      share_fps(app) == PACES[i])) {
          app->share_fps = PACES[i];
          share_keep(app);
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

      if (session_sharing(app->session)) {
        text("The screen shared now keeps how it started.", px(2), pt(2),
             pb(1), text_size(px(12)), line_height(px(16)),
             text_color(k->faint));
      }
    }
  }

  if (sound) {
    app->share_quiet = !app->share_quiet;
    share_keep(app);
  }

  dismiss(app, card, (civue_rect){}, anchor);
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

void stage_share(App *app) {
  Session *s = app->session;

  if (session_sharing(s)) {
    session_share_stop(s);
    return;
  }

  share_recall(app);

  ScreenOptions o = {
    .fps = share_fps(app),
    .most_wide = (uint32_t)share_tall(app) * 16 / 9,
    .most_tall = share_tall(app),
    .sound = !app->share_quiet && screen_has_sound(),
  };

  session_share(s, &o);
}

void stage_follow(App *app) {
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
/* the bar under the tiles.                                                   */
/* ========================================================================== */

static bool bar_button(App *app, civue_id id, civue_icon icon, float width,
                       float icon_size, civue_color color, const char *label,
                       bool quiet) {
  const Look *k = &app->look;
  bool pressed = false;

  div(key(id), flex, items_center, justify_center, flex_shrink_0, w(px(width)),
      h(10), rounded(lg), hover(bg(k->hover)), active(bg(k->pressed)),
      cursor_pointer) {
    civue_button_state state = button();

    pressed = state.activated;
    glyph(icon, icon_size, color);

    if (label && !quiet) {
      hint(app, id, &state.response, label, CIVUE_TOOLTIP_ABOVE);
    }
  }

  return pressed;
}

// a button and the arrow that opens its menu, as one. true when the
// button was pressed, the pair's rect in `anchor`.
static bool bar_pair(App *app, civue_id id, civue_icon icon, civue_color color,
                     const char *label, Popover popover, civue_rect *anchor) {
  const Look *k = &app->look;
  bool open = app->popover == popover;
  bool pressed = false;

  div(key(id), flex, items_center, flex_shrink_0, p(1), rounded(xl),
      bg(k->surface), border(1), border_color(k->border)) {
    *anchor = here();
    pressed = bar_button(app, id_at(id, 1), icon, 40, 20, color, label, open);

    civue_icon arrow = open ? CIVUE_ICON(mingcute, up_fill)
                            : CIVUE_ICON(mingcute, down_fill);

    if (bar_button(app, id_at(id, 2), arrow, 24, 16, k->subtle, nullptr,
                   true)) {
      app_toggle(app, popover);

      if (app->popover == popover) {
        devices_list(app);
      }
    }
  }

  return pressed;
}

static void controls(App *app, const Channel *c) {
  const Look *k = &app->look;
  Session *s = app->session;
  Store *store = s->store;
  civue_rect sound = {}, camera = {}, share = {};
  bool here_now = s->voice_channel_id == c->id;

  div(flex, items_center, justify_center, gap(2), flex_shrink_0, pb(4),
      text_size(px(14)), line_height(px(18))) {
    if (!here_now) {
      if (store_can(store, c, PERM_CONNECT)) {
        div(key(id("stage-join")), flex, items_center, gap(2), h(10), px(4),
            rounded(xl), bg(k->primary), hover(bg(k->primary_hover)),
            active(bg(k->primary_active)), text_color(k->on_primary),
            cursor_pointer) {
          if (button().activated) {
            voice_join(app, c->id);
          }

          icon(mingcute, phone_fill, size(px(18)));
          text(channel_is_private(c) ? "Join Call" : "Join Voice",
               font_weight(semibold));
        }

        // a call that rings the account is turned down from here too.
        const PrivateCall *call = store_call(store, c->id);

        if (call && call_rings(store, call)) {
          div(key(id("stage-decline")), flex, items_center, gap(2), h(10),
              px(4), rounded(xl), bg(k->danger), hover(bg(k->danger_hover)),
              active(bg(k->danger_active)), text_color(k->on_danger),
              cursor_pointer) {
            if (button().activated) {
              session_call_decline(s, c->id);
            }

            icon(mingcute, phone_off_fill, size(px(18)));
            text("Decline", font_weight(semibold));
          }
        }
      }
      else {
        text("You may not join this channel.", text_color(k->faint));
      }
    }
    else {
      bool muted = s->voice_mute || s->voice_deaf;
      civue_icon microphone =
        muted ? CIVUE_ICON(mingcute, mic_off_fill) : CIVUE_ICON(mingcute, mic_fill);

      if (bar_pair(app, id("stage-sound"), microphone,
                   muted ? k->critical_text : k->strong, muted ? "Unmute" : "Mute",
                   POPOVER_VOICE_SOUND, &sound)) {
        session_voice_mute(s, !muted);
      }

      // pictures need the call to be there, and the channel to allow them.
      bool may = store_can(store, c, PERM_STREAM);
      bool live = s->voice && voice_status(s->voice) == VOICE_CONNECTED;
      bool filming = s->voice_video, sharing = session_sharing(s);
      const char *film_label =
        !may ? "You may not share video here"
        : camera_denied() ? "Quarrel may not use the camera"
        : filming ? "Turn Off Camera"
                  : "Turn On Camera";
      const char *share_label = !may ? "You may not share video here"
                                : sharing ? "Stop Sharing"
                                          : "Share Your Screen";

      if (bar_pair(app, id("stage-camera"),
                   filming ? CIVUE_ICON(mingcute, camcorder_fill)
                           : CIVUE_ICON(mingcute, camcorder_off_fill),
                   filming ? k->positive : may && live ? k->strong : k->faint,
                   film_label, POPOVER_VOICE_CAMERA, &camera) &&
          may && live) {
        stage_film(app, !filming);
      }

      if (bar_pair(app, id("stage-share"), CIVUE_ICON(mingcute, monitor_fill),
                   sharing ? k->positive : may && live ? k->strong : k->faint,
                   share_label, POPOVER_VOICE_SHARE, &share) &&
          may && live) {
        stage_share(app);
      }

      div(key(id("stage-leave")), flex, items_center, justify_center, w(16),
          h(12), flex_shrink_0, rounded(xl), bg(k->danger),
          hover(bg(k->danger_hover)), active(bg(k->danger_active)),
          cursor_pointer) {
        civue_button_state state = button();

        if (state.activated) {
          session_voice_leave(s);
        }

        glyph(CIVUE_ICON(mingcute, phone_off_fill), 20, k->on_danger);
        hint(app, id("stage-leave"), &state.response, "Disconnect",
             CIVUE_TOOLTIP_ABOVE);
      }
    }
  }

  if (here_now) {
    sound_menu(app, sound);
    camera_menu(app, camera);
    share_menu(app, share);
  }
}

void voice_stage(App *app, Channel *c) {
  const Look *k = &app->look;
  const Store *store = app->session->store;
  const PrivateCall *call = store_call(store, c->id);
  bool anyone = call && call->nringing;

  for (size_t i = 0; i < store->nvoice_states && !anyone; i++) {
    anyone = store->voice_states[i].channel_id == c->id;
  }

  div(key(id("stage")), flex, flex_col, flex_1, min_h(0), bg(CIVUE_BLACK)) {
    div(key(id("stage-tiles")), relative, flex, items_center, justify_center,
        flex_1, min_h(0), m(4)) {
      civue_rect room = here();

      if (anyone) {
        tiles(app, c,
              xywh(0, 0, room.x1 - room.x0, room.y1 - room.y0));
      }
      else {
        text("No one is here yet.", text_color(k->faint));
      }
    }

    // why discord refused or ended a stream.
    if (app->session->voice_channel_id == c->id &&
        session_stream_error(app->session)) {
      text(session_stream_error(app->session), flex_shrink_0, self_center,
           pb(3), text_size(px(14)), line_height(px(18)),
           text_color(k->critical_text));
    }

    controls(app, c);
  }
}
